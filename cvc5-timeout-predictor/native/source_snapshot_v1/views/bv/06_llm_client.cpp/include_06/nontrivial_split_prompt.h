#ifndef STEERSMT_NONTRIVIAL_SPLIT_PROMPT_H
#define STEERSMT_NONTRIVIAL_SPLIT_PROMPT_H

// CPP-private, post-gate client configuration. No process-start initializer.
namespace steersmt::nontrivial_prompt {
struct Settings
{
  bool valid;
  bool enabled;
};

constexpr Settings parse(const char* raw)
{
  if (!raw) return {true, false};
  if (raw[0] == '0' && raw[1] == '\0') return {true, false};
  if (raw[0] == '1' && raw[1] == '\0') return {true, true};
  return {false, false};
}

constexpr const char* invalidReason()
{
  return "invalid CVC5_STEER_NONTRIVIAL_SPLIT_PROMPT: expected exactly 0 or 1";
}

constexpr const char* instructions()
{
  return "\n=== NONTRIVIAL BACKGROUND-THEORY SPLITS ===\n"
         "The JSON lemmas field contains speculative candidate cuts; they do not need to be entailed by F.\n"
         "Ignoring F and the current partial assignment, each candidate and its negation should both have a model in the background theory alone.\n"
         "Exclude clauses that are identically true or false in that theory, including simple single-variable monotonicity, full-range coverage, reflexivity, and their negations.\n"
         "Prefer one literal from the exact allowed atoms. Otherwise use a genuinely nontrivial cross-variable or multi-term OR clause with at most four literals. Do not force every candidate to be a unit clause.\n"
         "Return at most three semantically different candidates; return fewer rather than redundant or theory-trivial alternatives.\n"
         "In reason, explain the unresolved search bottleneck that the cut may separate, rather than proving that the clause is valid or entailed.\n"
         "Keep all earlier exact-atom, no-new-constant, literal-count and JSON-schema restrictions.\n";
}
}  // namespace steersmt::nontrivial_prompt
#endif
