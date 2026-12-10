#ifndef STEERSMT_SMTLIB_STATUS_FILTER_H
#define STEERSMT_SMTLIB_STATUS_FILTER_H

#include <cctype>
#include <string>

namespace steersmt {
namespace status_filter_detail {

inline bool space(char c)
{
  return std::isspace(static_cast<unsigned char>(c)) != 0;
}

// Read an unquoted SMT-LIB token, skipping whitespace and line comments.
inline std::string token(const std::string& text, std::size_t& pos)
{
  while (pos < text.size())
  {
    if (space(text[pos])) { ++pos; continue; }
    if (text[pos] != ';') break;
    while (pos < text.size() && text[pos] != '\n' && text[pos] != '\r') ++pos;
  }
  const std::size_t begin = pos;
  while (pos < text.size() && !space(text[pos]) && text[pos] != '(' &&
         text[pos] != ')' && text[pos] != ';' && text[pos] != '"' && text[pos] != '|')
    ++pos;
  return text.substr(begin, pos - begin);
}

}  // namespace status_filter_detail

// Remove top-level (set-info :status ...) commands from the LLM's input copy.
// Run before summaries, line extraction or truncation. Never edit solver input.
// Comments, strings (including doubled quotes), and quoted symbols are lexical
// boundaries, so status-looking text inside an assertion is left intact.
inline std::string strip_status_metadata(const std::string& text)
{
  enum class State { normal, comment, string_literal, quoted_symbol };
  State state = State::normal;
  std::size_t depth = 0, begin = 0, emitted = 0;
  bool remove = false;
  std::string out;
  auto erase_command = [&](std::size_t end) {
    out.append(text, emitted, begin - emitted);
    out.push_back(' ');  // Keep adjacent non-status tokens separate.
    for (std::size_t j = begin; j < end; ++j)
      if (text[j] == '\n' || text[j] == '\r') out.push_back(text[j]);
    emitted = end;
  };
  for (std::size_t i = 0; i < text.size(); ++i)
  {
    const char c = text[i];
    if (state == State::comment)
    {
      if (c == '\n' || c == '\r') state = State::normal;
      continue;
    }
    if (state == State::string_literal)
    {
      if (c == '"')
      {
        if (i + 1 < text.size() && text[i + 1] == '"') ++i;
        else state = State::normal;
      }
      continue;
    }
    if (state == State::quoted_symbol)
    {
      if (c == '|') state = State::normal;
      continue;
    }
    if (c == ';') { state = State::comment; continue; }
    if (c == '"') { state = State::string_literal; continue; }
    if (c == '|') { state = State::quoted_symbol; continue; }
    if (c == '(')
    {
      if (depth == 0)
      {
        begin = i;
        std::size_t p = i + 1;
        remove = status_filter_detail::token(text, p) == "set-info" &&
                 status_filter_detail::token(text, p) == ":status";
      }
      ++depth;
    }
    else if (c == ')' && depth > 0)
    {
      --depth;
      if (depth == 0 && remove) { erase_command(i + 1); remove = false; }
    }
  }
  // A truncated status command must not expose its value in a prompt either.
  if (depth > 0 && remove) erase_command(text.size());
  out.append(text, emitted, text.size() - emitted);
  return out;
}

}  // namespace steersmt
#endif
