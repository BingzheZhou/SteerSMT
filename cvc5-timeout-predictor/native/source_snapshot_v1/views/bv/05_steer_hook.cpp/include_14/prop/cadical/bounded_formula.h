// Bounded observation text only. Never stores an input Node or changes search.
#ifndef CVC5__PROP__CADICAL__BOUNDED_FORMULA_H
#define CVC5__PROP__CADICAL__BOUNDED_FORMULA_H

#include <cstddef>
#include <exception>
#include <ostream>
#include <streambuf>
#include <string>
#include <utility>

namespace cvc5::internal::prop::steer {
namespace detail {

class FormulaBuffer;

// Only the bounded stream buffer creates this signal. Ordinary exceptions
// raised by a printer retain their original types and propagate to the caller.
class FormulaLimitExceeded final : public std::exception
{
 public:
  const char* what() const noexcept override
  {
    return "bounded observation formula limit";
  }

 private:
  FormulaLimitExceeded() = default;
  friend class FormulaBuffer;
};

class FormulaBuffer final : public std::streambuf
{
 public:
  explicit FormulaBuffer(std::size_t limit) : d_limit(limit) {}
  const std::string& text() const noexcept { return d_text; }
  bool exceeded() const noexcept { return d_exceeded; }

 protected:
  std::streamsize xsputn(const char* text, std::streamsize count) override
  {
    if (count <= 0) return 0;
    const auto size = static_cast<std::size_t>(count);
    if (size > d_limit - d_text.size()) exceed();
    d_text.append(text, size);
    return count;
  }

  int_type overflow(int_type character) override
  {
    if (traits_type::eq_int_type(character, traits_type::eof()))
      return traits_type::not_eof(character);
    if (d_text.size() == d_limit) exceed();
    d_text.push_back(traits_type::to_char_type(character));
    return character;
  }

 private:
  [[noreturn]] void exceed()
  {
    d_exceeded = true;
    throw FormulaLimitExceeded();
  }
  const std::size_t d_limit;
  std::string d_text;
  bool d_exceeded = false;
};
}  // namespace detail

class BoundedFormula
{
 public:
  static constexpr std::size_t kLimit = 16000;

  const std::string& text() const noexcept { return d_text; }
  bool closed() const noexcept { return d_closed; }

  // Reset for a new input/formula. Appending batches otherwise preserves the
  // first-overflow boundary permanently, even if later assertions are small.
  void clear() noexcept
  {
    d_text.clear();
    d_closed = false;
  }

  // Used only by a caller's narrow observation-print exception handler.
  void discard() noexcept
  {
    d_text.clear();
    d_closed = true;
  }

  // Emit a Node directly into the fresh default-format stream, without first
  // materializing Node::toString(). Only a complete assertion is committed.
  // This bounds stream output/storage, not a Node printer's pre-output DAG
  // traversal (default printer semantics deliberately remain unchanged).
  // Overflow preserves the previous complete prefix and permanently closes
  // this cache. Other printer/allocation exceptions propagate unchanged and
  // cannot leave a partial assertion in d_text (std::string append is strong).
  template <class Writer>
  bool appendAssert(Writer&& emit, std::size_t limit = kLimit)
  {
    if (d_closed) return false;
    if (d_text.size() > limit)
    {
      d_closed = true;
      return false;
    }
    detail::FormulaBuffer buffer(limit - d_text.size());
    std::ostream out(&buffer);
    out.exceptions(std::ios_base::badbit | std::ios_base::failbit);
    try
    {
      out << "(assert ";
      std::forward<Writer>(emit)(out);
      out << ")\n";
      // Normal native printers never change the exception mask. Still refuse
      // to commit a buffer whose typed overflow was caught by a custom writer.
      if (buffer.exceeded())
      {
        d_closed = true;
        return false;
      }
      if (!out) throw std::ios_base::failure("observation printer stream failed");
      d_text.append(buffer.text());
      return true;
    }
    catch (const detail::FormulaLimitExceeded&)
    {
      d_closed = true;
      return false;
    }
  }

 private:
  std::string d_text;
  bool d_closed = false;
};

}  // namespace cvc5::internal::prop::steer
#endif
