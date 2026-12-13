#include "mikrojs/mik_color.h"

std::string mik_colorize(MikThemeToken token, std::string_view value) {
    /* ANSI color codes matching colors.ts ANSI_COLORS. A switch rather than a
     * table indexed by token: C++ has no array designators. */
    const char* open = nullptr;
    const char* close = "0";
    switch (token) {
        case MIK_TOKEN_ANNOTATION:
        case MIK_TOKEN_FUNCTION:
            open = "36"; /* cyan */
            break;
        case MIK_TOKEN_BOOLEAN:
        case MIK_TOKEN_DATE: /* stylize uses 'date' -> magenta in STYLES */
            open = "35"; /* magenta */
            break;
        case MIK_TOKEN_COMMENT:
        case MIK_TOKEN_UNDEFINED:
        case MIK_TOKEN_RESULT:
            open = "90"; /* grey */
            close = "39";
            break;
        case MIK_TOKEN_ERROR:
            open = "31;1"; /* bright_red */
            break;
        case MIK_TOKEN_WARNING:
        case MIK_TOKEN_NUMBER:
        case MIK_TOKEN_BIGINT: /* bigint -> yellow in STYLES */
            open = "33"; /* yellow */
            break;
        case MIK_TOKEN_IDENTIFIER:
            open = "32;1"; /* bright_green */
            break;
        case MIK_TOKEN_KEYWORD:
            open = "37;1"; /* bright_white */
            break;
        case MIK_TOKEN_NULL:
            open = "1"; /* bold */
            close = "22";
            break;
        case MIK_TOKEN_OTHER:
            open = "37"; /* white */
            break;
        case MIK_TOKEN_REGEXP:
            open = "31"; /* red */
            break;
        case MIK_TOKEN_STRING:
        case MIK_TOKEN_SYMBOL:
            open = "32"; /* green */
            break;
        case MIK_TOKEN_TYPE:
            open = "35;1"; /* bright_magenta */
            break;
        case MIK_TOKEN__COUNT:
            break;
    }
    if (!open) {
        return std::string(value);
    }
    std::string result;
    result.reserve(value.size() + 12);
    result += "\033[";
    result += open;
    result += 'm';
    result += value;
    result += "\033[";
    result += close;
    result += 'm';
    return result;
}
