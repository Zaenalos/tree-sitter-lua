#include "tree_sitter/parser.h"
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum TokenType {
  LONG_STRING,
  LONG_COMMENT_BODY,
  LONG_COMMENT_END,
  NUMERAL,
  ESCAPE_SEQUENCE,
  ERROR_RECOVERY,
};

void *tree_sitter_lua_external_scanner_create() { return NULL; }
void tree_sitter_lua_external_scanner_destroy(void *p) { (void)p; }
unsigned tree_sitter_lua_external_scanner_serialize(void *p, char *buf) {
  (void)p;
  (void)buf;
  return 0;
}
void tree_sitter_lua_external_scanner_deserialize(void *p, const char *buf,
                                                  unsigned n) {
  (void)p;
  (void)buf;
  (void)n;
}

// Scan long bracket body after the opening [=*[ has been consumed.
// Returns true on successful close, false on EOF.
static bool scan_long_bracket_body(TSLexer *lexer, int64_t level,
                                   bool leave_final_bracket) {
  while (!lexer->eof(lexer)) {
    if (lexer->lookahead == ']') {
      lexer->advance(lexer, false);
      int64_t closing_level = 0;
      while (lexer->lookahead == '=') {
        closing_level++;
        lexer->advance(lexer, false);
      }
      if (closing_level == level && lexer->lookahead == ']') {
        if (!leave_final_bracket)
          lexer->advance(lexer, false);
        return true;
      }
    } else {
      lexer->advance(lexer, false);
    }
  }
  return false;
}

static int64_t scan_opening_bracket(TSLexer *lexer) {
  if (lexer->lookahead != '[')
    return -1;
  lexer->advance(lexer, false);

  int64_t level = 0;
  while (lexer->lookahead == '=') {
    level++;
    lexer->advance(lexer, false);
  }

  if (lexer->lookahead != '[')
    return -1;
  lexer->advance(lexer, false);
  return level;
}

static bool is_space(int32_t c) {
  return c == ' ' || (c >= '\t' && c <= '\r');
}

static int hex_value(int32_t c) {
  if (c >= '0' && c <= '9')
    return c - '0';
  if (c >= 'A' && c <= 'F')
    return c - 'A' + 10;
  if (c >= 'a' && c <= 'f')
    return c - 'a' + 10;
  return -1;
}

static bool scan_digits(TSLexer *lexer, int base) {
  bool found = false;
  for (int d = hex_value(lexer->lookahead); d >= 0 && d < base;
       d = hex_value(lexer->lookahead)) {
    found = true;
    lexer->advance(lexer, false);
  }
  return found;
}

static bool scan_numeral(TSLexer *lexer) {
  int base = 10;
  bool has_digits = false;
  if (lexer->lookahead == '0') {
    lexer->advance(lexer, false);
    if (lexer->lookahead == 'x' || lexer->lookahead == 'X') {
      base = 16;
      lexer->advance(lexer, false);
    } else {
      has_digits = true;
    }
  }

  has_digits = scan_digits(lexer, base) || has_digits;
  if (lexer->lookahead == '.') {
    lexer->advance(lexer, false);
    has_digits = scan_digits(lexer, base) || has_digits;
  }
  if (!has_digits)
    return false;

  int32_t exponent = base == 16 ? 'p' : 'e';
  if (lexer->lookahead == exponent || lexer->lookahead == exponent - 'a' + 'A') {
    lexer->advance(lexer, false);
    if (lexer->lookahead == '+' || lexer->lookahead == '-')
      lexer->advance(lexer, false);
    if (!scan_digits(lexer, 10))
      return false;
  }

  // Lua rejects the whole numeral when it runs into another dot or a name.
  int32_t c = lexer->lookahead;
  return c != '.' && c != '_' && !(c >= 'a' && c <= 'z') &&
         !(c >= 'A' && c <= 'Z');
}

static bool scan_escape(TSLexer *lexer) {
  lexer->advance(lexer, false); // backslash
  int32_t c = lexer->lookahead;

  if (c >= '0' && c <= '9') {
    unsigned value = 0;
    for (unsigned i = 0; i < 3 && c >= '0' && c <= '9'; ++i) {
      value = 10 * value + (c - '0');
      lexer->advance(lexer, false);
      c = lexer->lookahead;
    }
    return value <= 255;
  }

  if (!c || c > 127)
    return false;
  lexer->advance(lexer, false);

  switch (c) {
  case '\r':
  case '\n':
    if (lexer->lookahead == (c == '\r' ? '\n' : '\r'))
      lexer->advance(lexer, false);
    return true;
  case 'z':
    while (is_space(lexer->lookahead))
      lexer->advance(lexer, false);
    return true;
  case 'x':
    for (unsigned i = 0; i < 2; ++i) {
      if (hex_value(lexer->lookahead) < 0)
        return false;
      lexer->advance(lexer, false);
    }
    return true;
  case 'u': {
    if (lexer->lookahead != '{')
      return false;
    lexer->advance(lexer, false);
    int digit = hex_value(lexer->lookahead);
    if (digit < 0)
      return false;
    uint32_t value = 0;
    do {
      if (value > INT32_MAX / 16)
        return false;
      value = value * 16 + digit;
      lexer->advance(lexer, false);
      digit = hex_value(lexer->lookahead);
    } while (digit >= 0);
    if (lexer->lookahead != '}')
      return false;
    lexer->advance(lexer, false);
    return true;
  }
  default:
    return strchr("abfnrtv\\\"'", (int)c) != NULL;
  }
}

bool tree_sitter_lua_external_scanner_scan(void *payload, TSLexer *lexer,
                                           const bool *valid_symbols) {
  (void)payload;

  if (valid_symbols[ERROR_RECOVERY])
    return false;

  if (valid_symbols[LONG_COMMENT_END] && lexer->lookahead == ']') {
    lexer->advance(lexer, false);
    lexer->mark_end(lexer);
    lexer->result_symbol = LONG_COMMENT_END;
    return true;
  }

  // This token starts immediately after "--". Leave the last ']' for a
  // required token so a comment reaching EOF reports a missing closer.
  if (valid_symbols[LONG_COMMENT_BODY] && lexer->lookahead == '[') {
    int64_t level = scan_opening_bracket(lexer);
    if (level < 0)
      return false;
    scan_long_bracket_body(lexer, level, true);
    lexer->mark_end(lexer);
    lexer->result_symbol = LONG_COMMENT_BODY;
    return true;
  }

  if (valid_symbols[ESCAPE_SEQUENCE] && lexer->lookahead == '\\') {
    if (!scan_escape(lexer))
      return false;
    lexer->mark_end(lexer);
    lexer->result_symbol = ESCAPE_SEQUENCE;
    return true;
  }

  if (valid_symbols[LONG_STRING] || valid_symbols[NUMERAL]) {
    while (is_space(lexer->lookahead))
      lexer->advance(lexer, true);
  }

  if (valid_symbols[LONG_STRING] && lexer->lookahead == '[') {
    int64_t level = scan_opening_bracket(lexer);
    if (level < 0 || !scan_long_bracket_body(lexer, level, false))
      return false;
    lexer->mark_end(lexer);
    lexer->result_symbol = LONG_STRING;
    return true;
  }

  if (valid_symbols[NUMERAL] && scan_numeral(lexer)) {
    lexer->mark_end(lexer);
    lexer->result_symbol = NUMERAL;
    return true;
  }

  return false;
}
