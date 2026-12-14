// Copyright (C) 2020 T. Zachary Laine
//
// Distributed under the Boost Software License, Version 1.0. (See
// accompanying file LICENSE_1_0.txt or copy at
// http://www.boost.org/LICENSE_1_0.txt)

// A JSON parsing benchmark.  The grammar is the one from example/json.cpp;
// the only change is that the object_insert action uses bp::get() to access
// the tuple elements, so that this also builds without Boost.Hana.
//
// Usage: json_benchmark [options] <file.json>...
//
//   --label <text>      Text to put in the first column of the output.
//   --min-time <sec>    Keep parsing each input for at least this long.
//   --min-iters <n>     Parse each input at least this many times.
//   --max-iters <n>     Parse each input at most this many times.
//
// Each file is parsed from three kinds of input:
//
//   string             bp::parse() on a std::string
//   string+as_utf32    bp::parse() on a std::string | bp::as_utf32
//   string_view+as_utf32
//                      bp::parse() on a std::string_view | bp::as_utf32, as
//                      example/json.cpp does it
//
// One line of CSV is written to stdout for each file and kind of input.

#include "json.hpp"

#include <boost/parser/parser.hpp>
#include <boost/parser/transcode_view.hpp>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstdint>
#include <cstdlib>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <vector>

#if defined(_MSC_VER)
#include <crtdbg.h>
#endif


namespace json {

    namespace bp = ::boost::parser;
    using namespace bp::literals;

    // The JSON spec imposes a limit on how deeply JSON data structures are
    // allowed to nest.  This exception is thrown when that limit is exceeded
    // during the parse.
    template<typename Iter>
    struct excessive_nesting : std::runtime_error
    {
        excessive_nesting(Iter it) :
            runtime_error("excessive_nesting"),
            iter(it)
        {}
        Iter iter;
    };


    // The only globals we need to parse JSON are: "How many data structures
    // deep are we?", and "What is the limit of open data structures
    // allowed?".
    struct global_state
    {
        int recursive_open_count = 0;
        int max_recursive_open_count = 0;
    };

    // When matching paired UTF-16 surrogates, we need to track a bit of state
    // between matching the first and second UTF-16 code units: namely, the
    // value of the first code unit.
    struct double_escape_locals
    {
        int first_surrogate = 0;
    };


    // Here are all the rules declared.  I've given them names that are
    // end-user friendly, so that if there is a parse error, you get a message
    // like "expected four hexadecimal digits here:", instead of "expected
    // hex_4 here:".

    bp::rule<class ws> const ws = "whitespace";

    bp::rule<class string_char, uint32_t> const string_char =
        "code point (code points <= U+001F must be escaped)";
    bp::rule<class four_hex_digits, uint32_t> const hex_4 =
        "four hexadecimal digits";
    bp::rule<class escape_seq, uint32_t> const escape_seq =
        "\\uXXXX hexadecimal escape sequence";
    bp::rule<class escape_double_seq, uint32_t, double_escape_locals> const
        escape_double_seq = "\\uXXXX hexadecimal escape sequence";
    bp::rule<class single_escaped_char, uint32_t> const single_escaped_char =
        "'\"', '\\', '/', 'b', 'f', 'n', 'r', or 't'";

    bp::rule<class null, value> const null = "null";
    bp::rule<class string, std::string> const string = "string";
    bp::rule<class number, double> const number = "number";
    bp::rule<class object_element, boost::parser::tuple<std::string, value>> const
        object_element = "object-element";
    bp::rule<class object_tag, value> const object_p = "object";
    bp::rule<class array_tag, value> const array_p = "array";

    bp::rule<class value_tag, value> const value_p = "value";



    // JSON limits whitespace to just these four characters.
    auto const ws_def = '\x09'_l | '\x0a' | '\x0d' | '\x20';

    // Since our json object representation, json::value, is polymorphic, and
    // since its default-constructed state represents the JSON value "null",
    // we need to tell a json::value that it is an object (similar to a map)
    // before we start inserting values into it.  That's why we need
    // object_init.
    auto object_init = [](auto & ctx) {
        auto & globals = _globals(ctx);
        if (globals.max_recursive_open_count < ++globals.recursive_open_count)
            throw excessive_nesting(_where(ctx).begin());
        _val(ctx) = object();
    };

    // We need object_insert because we can't just insert into the json::value
    // itself.  The json::value does not have an insert() member, because if
    // it is currently holding a number, that makes no sense.  So, for a
    // json::value x, we need to call get<object>(x) to get the object
    // interface.
    auto object_insert = [](auto & ctx) {
        value & v = _val(ctx);
        get<object>(v).insert(std::make_pair(
            std::move(bp::get(_attr(ctx), 0_c)),
            std::move(bp::get(_attr(ctx), 1_c))));
    };

    // These are the array analogues of the object semantic actions above.
    auto array_init = [](auto & ctx) {
        auto & globals = _globals(ctx);
        if (globals.max_recursive_open_count < ++globals.recursive_open_count)
            throw excessive_nesting(_where(ctx).begin());
        _val(ctx) = array();
    };
    auto array_append = [](auto & ctx) {
        value & v = _val(ctx);
        get<array>(v).push_back(std::move(_attr(ctx)));
    };

    // escape_double_seq is used to match pairs of UTF-16 surrogates that form
    // a single code point.  So, after matching one UTF-16 code unit c, we
    // only want to keep going if c is a lead/high surrogate.
    auto first_hex_escape = [](auto & ctx) {
        auto & locals = _locals(ctx);
        uint32_t const cu = _attr(ctx);
        if (!boost::parser::detail::text::high_surrogate(cu))
            _pass(ctx) = false; // Not a high surrogate; explicitly fail the parse.
        else
            locals.first_surrogate = cu; // Save this initial code unit for later.
    };
    // This is also used in escape_double_seq.  When we get to this action, we
    // know we've already matched a high surrogate, and so this one had better
    // be a low surrogate, or we have a (local) parse failure.
    auto second_hex_escape = [](auto & ctx) {
        auto & locals = _locals(ctx);
        uint32_t const cu = _attr(ctx);
        if (!boost::parser::detail::text::low_surrogate(cu)) {
            _pass(ctx) = false; // Not a low surrogate; explicitly fail the parse.
        } else {
            // Success!  Write to the rule's attribute the code point that the
            // first and second code points form.
            uint32_t const high_surrogate_min = 0xd800;
            uint32_t const low_surrogate_min = 0xdc00;
            uint32_t const surrogate_offset =
                0x10000 - (high_surrogate_min << 10) - low_surrogate_min;
            uint32_t const first_cu = locals.first_surrogate;
            _val(ctx) = (first_cu << 10) + cu + surrogate_offset;
        }
    };

    // We don't want to use boost::parser::hex directly, since it has a
    // variable number of digits.  We want to match exactly 4 digits, and this
    // is how we declare a hexadecimal parser that matches exactly 4.
    auto const hex_4_def = boost::parser::uint_.base<16>().digits<4>();

    // We use > here instead of >>, because once we see \u, we know that
    // exactly four hex digits must follow -- no other production rule starts
    // with \u.
    auto const escape_seq_def = "\\u" > hex_4;

    // This uses the actions above and the simpler rule escape_seq to find
    // matched UTF-16 surrogate pairs.
    auto const escape_double_seq_def =
        escape_seq[first_hex_escape] >> escape_seq[second_hex_escape];

    // This symbol table recognizes each character that can appear right after
    // an escaping backslash, and, if it finds one, produces the associated
    // code point as its attribute.
    bp::symbols<uint32_t> const single_escaped_char_def = {
        {"\"", 0x0022u},
        {"\\", 0x005cu},
        {"/", 0x002fu},
        {"b", 0x0008u},
        {"f", 0x000cu},
        {"n", 0x000au},
        {"r", 0x000du},
        {"t", 0x0009u}};

    // A string may be a matched UTF-16 escaped surrogate pair, a single
    // escaped UTF-16 code unit treated as a whole code point, a single
    // escaped character like \f, or any other code point outside the range
    // [0x0000u, 0x001fu].  Note that we had to put escape_double_seq before
    // escape_seq.  Otherwise, escape_seq would eat all the escape sequences
    // before escape_double_seq could try to match them.
    auto const string_char_def = escape_double_seq | escape_seq |
                                 ('\\'_l > single_escaped_char) |
                                 (bp::cp - bp::char_(0x0000u, 0x001fu));

    // If we see the special token null, treat that as a default-constructed
    // json::value.  Note that we could have done this with a semantic action,
    // but it is best to do everything you can without semantic actions;
    // they're a lot of code.
    auto const null_def = "null" >> bp::attr(value());

    auto const string_def = bp::lexeme['"' >> *(string_char - '"') > '"'];

    // Since the JSON format for numbers is not exactly what
    // boost::parser::double_ accepts (double_ accepts too much), we need to
    // parse a JSON number as a sequence of characters, and then pass the
    // result to double_ to actually get the numeric value.  This action does
    // that.  The parser uses boost::parser::raw to produce the subrange of
    // the input that covers the number as an attribute, which is used here.
    auto parse_double = [](auto & ctx) {
        auto const cp_range = _attr(ctx);
        auto cp_first = cp_range.begin();
        auto const cp_last = cp_range.end();

        auto const result = bp::prefix_parse(cp_first, cp_last, bp::double_);
        if (result) {
            _val(ctx) = *result;
        } else {
            // This would be more efficient if we used
            // boost::container::small_vector, or std::inplace_vector from
            // C++26.
            std::vector<char> chars(cp_first, cp_last);
            auto const chars_first = &*chars.begin();
            auto chars_last = chars_first + chars.size();
            _val(ctx) = std::strtod(chars_first, &chars_last);
        }
    };

    // As indicated above, we want to match the specific formats JSON allows,
    // and then re-parse the resulting matched range within the semantic
    // action.
    auto const number_def =
        bp::raw[bp::lexeme
                    [-bp::char_('-') >>
                     (bp::char_('1', '9') >> *bp::digit | bp::char_('0')) >>
                     -(bp::char_('.') >> +bp::digit) >>
                     -(bp::char_("eE") >> -bp::char_("+-") >> +bp::digit)]]
               [parse_double];

    // Note how, in the next three parsers, we turn off backtracking by using
    // > instead of >>, once we know that there is no backtracking alternative
    // that might match if we fail to match the next element.  This produces
    // much better error messages than if you always use >>.

    auto const object_element_def = string > ':' > value_p;

    auto const object_p_def = '{'_l[object_init] >>
                              -(object_element[object_insert] % ',') > '}';

    auto const array_p_def = '['_l[array_init] >>
                             -(value_p[array_append] % ',') > ']';

    // This is the top-level parser.
    auto const value_p_def =
        number | bp::bool_ | null | string | array_p | object_p;

    // Here, we define all the rules we've declared above, which also connects
    // each rule to its _def-suffixed parser.
    BOOST_PARSER_DEFINE_RULES(
        ws,
        hex_4,
        escape_seq,
        escape_double_seq,
        single_escaped_char,
        string_char,
        null,
        string,
        number,
        object_element,
        object_p,
        array_p,
        value_p);

    // Parses r, which may be any range that bp::parse() accepts.  The
    // grammar's limit on open arrays and objects is turned off, because it
    // counts every array and object in the input, not just the nested ones.
    template<typename R>
    std::optional<value> parse(R const & r)
    {
        global_state globals{0, INT_MAX};
        bp::callback_error_handler error_handler(
            [](std::string const & msg) { std::cerr << msg; });
        auto const parser = bp::with_error_handler(
            bp::with_globals(value_p, globals), error_handler);
        return bp::parse(r, parser, ws);
    }

}

namespace {

    struct options
    {
        std::string label = "unlabeled";
        double min_time = 1.0;
        int min_iters = 3;
        int max_iters = 1000;
        std::vector<std::string> files;
    };

    options parse_options(int argc, char * argv[])
    {
        options retval;
        for (int i = 1; i < argc; ++i) {
            std::string_view const arg = argv[i];
            auto const next = [&]() -> char const * {
                if (i + 1 == argc) {
                    std::cerr << arg << " requires an argument.\n";
                    std::exit(1);
                }
                return argv[++i];
            };
            if (arg == "--label")
                retval.label = next();
            else if (arg == "--min-time")
                retval.min_time = std::atof(next());
            else if (arg == "--min-iters")
                retval.min_iters = std::atoi(next());
            else if (arg == "--max-iters")
                retval.max_iters = std::atoi(next());
            else
                retval.files.push_back(std::string(arg));
        }
        if (retval.files.empty()) {
            std::cerr << "Usage: " << argv[0]
                      << " [--label <text>] [--min-time <sec>] "
                         "[--min-iters <n>] [--max-iters <n>] <file.json>...\n";
            std::exit(1);
        }
        return retval;
    }

    std::string file_slurp(std::string const & filename)
    {
        std::ifstream ifs(filename, std::ios::binary);
        if (!ifs) {
            std::cerr << "Unable to read file '" << filename << "'.\n";
            std::exit(1);
        }
        std::stringstream ss;
        ss << ifs.rdbuf();
        return ss.str();
    }

    std::string basename(std::string const & filename)
    {
        auto const pos = filename.find_last_of("/\\");
        return pos == std::string::npos ? filename : filename.substr(pos + 1);
    }

    // FNV-1a.
    std::uint64_t hash(std::uint64_t seed, char const * first, std::size_t n)
    {
        for (std::size_t i = 0; i < n; ++i) {
            seed ^= (unsigned char)first[i];
            seed *= 1099511628211ull;
        }
        return seed;
    }

    // Used to check that every build of the benchmark produces the same
    // parse result.  The order of the elements of an object does not matter.
    std::uint64_t hash(json::value const & v)
    {
        std::uint64_t retval = 14695981039346656037ull;
        char const kind = (char)v.kind();
        retval = hash(retval, &kind, 1);
        switch (v.kind()) {
        case json::value_kind::object:
            for (auto const & element : json::get<json::object>(v)) {
                std::string const & key = element.first;
                retval += hash(hash(element.second), key.data(), key.size());
            }
            break;
        case json::value_kind::array:
            for (auto const & element : json::get<json::array>(v)) {
                std::uint64_t const value_hash = hash(element);
                retval = hash(retval, (char const *)&value_hash, 8);
            }
            break;
        case json::value_kind::number: {
            double const d = json::get<double>(v);
            retval = hash(retval, (char const *)&d, sizeof(d));
            break;
        }
        case json::value_kind::string: {
            std::string_view const str = json::get<std::string_view>(v);
            retval = hash(retval, str.data(), str.size());
            break;
        }
        case json::value_kind::boolean: {
            char const b = json::get<bool>(v);
            retval = hash(retval, &b, 1);
            break;
        }
        case json::value_kind::null: break;
        }
        return retval;
    }

    template<typename ParseFunc>
    void run(
        options const & opts,
        std::string const & filename,
        std::size_t bytes,
        std::string_view input_kind,
        ParseFunc parse)
    {
        using clock = std::chrono::steady_clock;

        std::vector<double> times_ms;
        std::uint64_t result_hash = 0;
        double total_s = 0.0;
        std::cerr << "Parsing " << basename(filename) << " as " << input_kind
                  << " ..." << std::endl;
        while ((int)times_ms.size() < opts.max_iters &&
               ((int)times_ms.size() < opts.min_iters ||
                total_s < opts.min_time)) {
            auto const start = clock::now();
            auto result = parse();
            auto const stop = clock::now();

            if (!result) {
                std::cerr << "Failed to parse '" << filename << "' as "
                          << input_kind << ".\n";
                std::exit(1);
            }
            if (times_ms.empty())
                result_hash = hash(*result);

            double const s =
                std::chrono::duration<double>(stop - start).count();
            times_ms.push_back(s * 1000.0);
            total_s += s;
        }

        std::sort(times_ms.begin(), times_ms.end());
        double const min = times_ms.front();
        double const median = times_ms[times_ms.size() / 2];
        double mean = 0.0;
        for (double x : times_ms) {
            mean += x;
        }
        mean /= times_ms.size();

        std::cout << opts.label << ',' << basename(filename) << ',' << bytes
                  << ',' << input_kind << ',' << times_ms.size() << ',' << min
                  << ',' << median << ',' << mean << ',' << std::hex
                  << result_hash << std::dec << std::endl;
    }

}

int main(int argc, char * argv[])
{
    options const opts = parse_options(argc, argv);

#if defined(_MSC_VER)
    // Report a failed assertion of the debug runtime on stderr, instead of
    // in a dialog box that nobody is there to close.
    for (int const type : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
        _CrtSetReportMode(type, _CRTDBG_MODE_FILE);
        _CrtSetReportFile(type, _CRTDBG_FILE_STDERR);
    }
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#endif

    std::cout
        << "label,file,bytes,input,iterations,min_ms,median_ms,mean_ms,hash\n";

    for (auto const & filename : opts.files) {
        std::string const str = file_slurp(filename);
        std::string_view const sv = str;

        run(opts, filename, str.size(), "string", [&] {
            return json::parse(str);
        });
        run(opts, filename, str.size(), "string+as_utf32", [&] {
            return json::parse(str | boost::parser::as_utf32);
        });
        run(opts, filename, str.size(), "string_view+as_utf32", [&] {
            return json::parse(sv | boost::parser::as_utf32);
        });
    }

    return 0;
}
