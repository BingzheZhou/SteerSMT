"""Bounded stdlib inference for the frozen held-family conflict score."""

from hashlib import sha256
import json
import math


SCHEMA = "public_cvc5_16c_held_family_conflict_score_portable_v1"
REFERENCE_SHA = "87b9ecbaafebf5dda5c427cfa1d35e7251c58411bd8f59d564df98136900f61a"
CORE = (
    "conflicts_q50", "decisions_q50", "process_cpu_s_q50", "native_trail_size_q50",
    "cpu5_conflict_rate_q50", "cpu5_decision_rate_q50", "cpu20_conflict_rate_q50",
    "cpu20_decision_rate_q50", "fresh_observed_workers", "stale_observed_workers",
    "registered_unknown_workers", "explicit_retired_workers", "population_unknown",
)
THEORIES = ("QF_LIA", "QF_LRA", "QF_NIA", "QF_BV")
LOGIC = tuple("input_logic_" + theory for theory in THEORIES)
DERIVED = ("conflict_rate_drop", "conflict_rate_increase")
FEATURES = CORE + ("actual_elapsed_s",) + LOGIC + DERIVED
ARITHMETIC = frozenset(("QF_LIA", "QF_LRA", "QF_NIA"))


def finite(value):
    if type(value) not in (int, float):
        return False
    try:
        return math.isfinite(value)
    except OverflowError:
        return False


def require(ok, reason):
    if not ok:
        raise ValueError(reason)


def unique(items):
    result = dict(items)
    require(len(items) == len(result), "Duplicate score-object keys")
    return result


def encode(item):
    return (json.dumps(item, sort_keys=True, separators=(",", ":"), allow_nan=False) + "\n").encode("ascii")


def values_for(progress, elapsed_s, logic):
    require(type(progress) is dict and set(progress) == set(CORE), "Exact native 13-field ABI")
    require(logic in ARITHMETIC and finite(elapsed_s) and 0 <= elapsed_s < 600,
            "Arithmetic logic and actual native capture elapsed seconds")
    require(all(value is None or (finite(value) and value >= 0) for value in progress.values()),
            "Features are finite nonnegative numbers or null")
    require(finite(progress["fresh_observed_workers"]) and progress["fresh_observed_workers"] >= 1,
            "At least one eligible fresh native worker")
    values = dict(progress)
    short, long = (progress[f"cpu{seconds}_conflict_rate_q50"] for seconds in (5, 20))
    ratio = short / long if short is not None and long else None
    require(ratio is None or math.isfinite(ratio), "Finite short/long conflict ratio")
    values["actual_elapsed_s"] = elapsed_s
    values.update(zip(LOGIC, (int(logic == item) for item in THEORIES)))
    values["conflict_rate_drop"] = max(0, 1 - ratio) if ratio is not None else None
    values["conflict_rate_increase"] = max(0, ratio - 1) if ratio is not None else None
    return values


def score(values, columns, coefficients):
    contributions = [coefficients[0]]
    for column, weight in zip(columns, coefficients[1:]):
        value = values[column["feature"]]
        if column["kind"] == "missing_mask":
            value = float(value is None)
        else:
            value = column["mean"] if value is None else math.log1p(value)
        contributions.append((value - column["mean"]) / column["std"] * weight)
    logit = math.fsum(contributions)
    require(math.isfinite(logit), "Finite coefficient-weighted logit")
    if logit >= 0:
        return 1 / (1 + math.exp(-logit))
    exp_logit = math.exp(logit)
    return exp_logit / (1 + exp_logit)


def seal(model):
    require(type(model) is dict and set(model) == {"columns", "weights"}, "Exact scaled logistic parameters")
    cols, weights = model["columns"], model["weights"]
    require(type(cols) is list and type(weights) is list and len(weights) == len(cols) + 1
            and 0 < len(cols) <= 2 * len(FEATURES) and all(finite(value) for value in weights),
            "Bounded finite scaled logistic weights")
    ordering = []
    for row in cols:
        require(type(row) is dict and set(row) == {"feature", "kind", "mean", "std"}
                and row["feature"] in FEATURES and row["kind"] in ("log_value", "missing_mask")
                and finite(row["mean"]) and finite(row["std"]) and row["std"] > 0, "Exact finite column scaler")
        ordering.append((FEATURES.index(row["feature"]), int(row["kind"] == "missing_mask")))
    require(ordering == sorted(set(ordering)), "Unique reference feature and missingness-mask ordering")
    return tuple(cols), tuple(weights)


def bind(blob, digest, *, logic, held_family):
    """Return predict(progress, actual_capture_elapsed_s) for one preselected fold."""
    require(type(blob) is bytes and 0 < len(blob) <= 64 * 1024 and sha256(blob).hexdigest() == digest,
            "Exact immutable portable model bytes")
    document = json.loads(blob.decode("ascii"), object_pairs_hook=unique)
    require(type(document) is dict and document.get("schema") == SCHEMA
            and document.get("held_family_reference_sha256") == REFERENCE_SHA
            and tuple(document["feature_order"]) == FEATURES and encode(document) == blob
            and logic in ARITHMETIC and isinstance(held_family, str), "Exact experiment and feature schema")
    entry = [fold for fold in document["folds"] if fold["held_families"][logic] == held_family]
    require(len(entry) == 1, "Exact held family from the frozen evaluation")
    columns, coefficients = seal(entry[0]["model"])

    def infer(progress, elapsed_s):
        return score(values_for(progress, elapsed_s, logic), columns, coefficients)

    return infer
