#include <unordered_map>
#include "Contract.hpp"
#include "r_api.hpp"
#include "utilities.hpp"
#include "compat.h"

std::vector<Contract*> contracts;
std::vector<bool> contract_status;

void initialize_contracts() {
    contract_status.push_back(true);
}

void accumulate_contract(Contract* contract) {
    contracts.push_back(contract);
}

const Contract& get_contract(int index) {
    return *contracts[index];
}

/* The calls recorded in the "record" mode (`contractr.tyr.mode`). A call is
 * stored once per distinct observation (function, call site, and the type at
 * each position), with a count: monitoring base records millions of calls,
 * nearly all alike. `call_id` is the id of the first such call. */
struct ObservedCall {
    std::vector<Contract*> parts;
    double count;
};
static std::vector<ObservedCall> observed;
static std::unordered_map<std::string, std::size_t> observed_index;
static bool record_mode = false;

static void clear_observed() {
    for (ObservedCall& call: observed) {
        for (Contract* part: call.parts)
            delete part;
    }
    observed.clear();
    observed_index.clear();
}

static std::string observed_key(const std::vector<Contract*>& parts) {
    const Contract& first = *parts.front();
    std::string key = first.get_package_name() + '\x1f' +
                      first.get_function_name() + '\x1f' +
                      first.get_call_trace();
    for (const Contract* part: parts)
        key += '\x1f' + std::to_string(part->get_parameter_position()) +
               '\x1e' + part->get_actual_type();
    return key;
}

SEXP r_tyr_configure(SEXP r_record) {
    record_mode = Rf_asLogical(r_record) == TRUE;
    return R_NilValue;
}

/* Records a call in the "record" mode: one row per position (`positions`, -1
 * for the return value), with its parameter name and observed type. */
SEXP r_tyr_record_observed(SEXP r_call_id,
                           SEXP r_call_trace,
                           SEXP r_package_name,
                           SEXP r_function_name,
                           SEXP r_positions,
                           SEXP r_names,
                           SEXP r_actuals) {
    auto string_of = [](SEXP s) -> std::string {
        SEXP c = Rf_asChar(s);
        return c == NA_STRING ? std::string() : std::string(CHAR(c));
    };
    std::string trace = string_of(r_call_trace);
    std::string package_name = string_of(r_package_name);
    std::string function_name = string_of(r_function_name);
    int n = LENGTH(r_positions);
    if (n == 0)
        return R_NilValue;

    std::vector<Contract*> parts;
    for (int i = 0; i < n; ++i) {
        Contract* part = new Contract();
        part->set_call_id(Rf_asInteger(r_call_id));
        part->set_call_trace(trace);
        part->set_package_name(package_name);
        part->set_function_name(function_name);
        part->set_parameter_position(INTEGER(r_positions)[i]);
        part->set_parameter_name(CHAR(STRING_ELT(r_names, i)));
        part->set_verdict(CHAR(STRING_ELT(r_actuals, i)), "", "", NA_INTEGER, "");
        parts.push_back(part);
    }
    std::string key = observed_key(parts);
    auto found = observed_index.find(key);
    if (found != observed_index.end()) {
        observed[found->second].count += 1;
        for (Contract* part: parts)
            delete part;
        return R_NilValue;
    }
    observed_index.emplace(std::move(key), observed.size());
    observed.push_back(ObservedCall{std::move(parts), 1});
    return R_NilValue;
}

/* Re-entrancy guard. The code injected into a monitored function calls R
 * closures (`returnValue`, `:::`, contractr's own functions). When the
 * monitored package is base, these are monitored too. The injected code
 * enters through `r_tyr_enter`, which refuses while contractr's own code runs,
 * so a call made from inside contractr is not monitored. */
static int tyr_inside = 0;

SEXP r_tyr_enter() {
    if (tyr_inside > 0 || contracts_are_disabled())
        return Rf_ScalarLogical(FALSE);
    ++tyr_inside;
    return Rf_ScalarLogical(TRUE);
}

SEXP r_tyr_leave() {
    if (tyr_inside > 0)
        --tyr_inside;
    return R_NilValue;
}

SEXP r_tyr_reset() {
    tyr_inside = 0;
    return R_NilValue;
}

SEXP r_clear_contracts() {
    for (int i = 0; i < contracts.size(); ++i) {
        delete contracts[i];
    }
    contracts.clear();
    clear_observed();
    return R_NilValue;
}

SEXP r_enable_contracts() {
    contract_status.push_back(true);
    return R_NilValue;
}

SEXP r_disable_contracts() {
    contract_status.push_back(false);
    return R_NilValue;
}

SEXP r_reinstate_contract_status() {
    contract_status.pop_back();
    return R_NilValue;
}

bool contracts_are_enabled() {
    return contract_status.back();
}

bool contracts_are_disabled() {
    return !contracts_are_enabled();
}

SEXP r_capture_contracts(SEXP sym, SEXP env, SEXP r_separate) {
    bool separate = Rf_asLogical(r_separate);
    std::vector<Contract*> saved_contracts(std::move(contracts));
    contracts = std::vector<Contract*>();
    std::vector<ObservedCall> saved_observed(std::move(observed));
    std::unordered_map<std::string, std::size_t> saved_index(
        std::move(observed_index));
    observed = std::vector<ObservedCall>();
    observed_index.clear();

    PROTECT(sym);
    PROTECT(env);

    SEXP code = PROTECT(contractr_findVarInFrame(env, sym));
    SEXP result = PROTECT(Rf_eval(code, env));
    SEXP r_contracts = PROTECT(r_get_contracts());

    /* With `separate`, delete the contracts that `code` recorded. */
    if (separate) {
        r_clear_contracts();
    }
    /* Without `separate`, add the contracts of `code` to the earlier ones. */
    else {
        saved_contracts.reserve(saved_contracts.size() + contracts.size());
        saved_contracts.insert(
            saved_contracts.end(), contracts.begin(), contracts.end());
        for (ObservedCall& call: observed) {
            std::string key = observed_key(call.parts);
            auto found = saved_index.find(key);
            if (found == saved_index.end()) {
                saved_index.emplace(std::move(key), saved_observed.size());
                saved_observed.push_back(std::move(call));
            } else {
                saved_observed[found->second].count += call.count;
                for (Contract* part: call.parts)
                    delete part;
            }
        }
        observed.clear();
    }

    contracts = std::move(saved_contracts);
    observed = std::move(saved_observed);
    observed_index = std::move(saved_index);

    SEXP list =
        PROTECT(create_list({result, r_contracts}, {"result", "contracts"}));

    UNPROTECT(6);

    return list;
}

SEXP r_get_contracts() {
    /* The rows of the monitored calls, then those of the calls recorded in
     * the "record" mode, with their count. */
    std::vector<std::pair<const Contract*, double>> rows;
    rows.reserve(contracts.size());
    for (const Contract* contract: contracts)
        rows.emplace_back(contract, 1);
    for (const ObservedCall& call: observed) {
        for (const Contract* part: call.parts)
            rows.emplace_back(part, call.count);
    }
    int size = rows.size();
    auto row = [&rows](int index) -> const Contract& {
        return *rows[index].first;
    };

    auto get_call_id = [&](int index) -> int {
        return row(index).get_call_id();
    };

    auto get_call_trace = [&](int index) -> std::string {
        return row(index).get_call_trace();
    };

    auto get_package_name = [&](int index) -> std::string {
        return row(index).get_package_name();
    };

    auto get_function_name = [&](int index) -> std::string {
        return row(index).get_function_name();
    };

    auto get_parameter_position = [&](int index) -> int {
        return row(index).get_parameter_position();
    };

    auto get_parameter_name = [&](int index) -> std::string {
        return row(index).get_parameter_name();
    };

    auto get_actual_type = [&](int index) -> std::string {
        return row(index).get_actual_type();
    };

    auto get_expected_type = [&](int index) -> std::string {
        return row(index).get_expected_type();
    };

    /* Gives `NA` for a row with an empty string. */
    auto optional_strings = [&](const std::string& (Contract::*get)() const) {
        SEXP result = PROTECT(Rf_allocVector(STRSXP, size));
        for (int i = 0; i < size; ++i) {
            const std::string& s = (row(i).*get)();
            SET_STRING_ELT(result, i, s.empty() ? NA_STRING : Rf_mkChar(s.c_str()));
        }
        UNPROTECT(1);
        return result;
    };

    auto get_origin = [&](int index) -> int {
        return row(index).get_origin();
    };

    std::vector<SEXP> columns = {
        PROTECT(create_integer_vector(size, get_call_id)),
        PROTECT(create_character_vector(size, get_call_trace)),
        PROTECT(create_character_vector(size, get_package_name)),
        PROTECT(create_character_vector(size, get_function_name)),
        PROTECT(create_integer_vector(size, get_parameter_position)),
        PROTECT(create_character_vector(size, get_parameter_name)),
        PROTECT(create_character_vector(size, get_actual_type)),
        PROTECT(create_character_vector(size, get_expected_type)),
        PROTECT(optional_strings(&Contract::get_verdict)),
        PROTECT(create_integer_vector(size, get_origin)),
        PROTECT(optional_strings(&Contract::get_blame))};

    std::vector<std::string> names = {"call_id",
                                      "call_trace",
                                      "package_name",
                                      "function_name",
                                      "parameter_position",
                                      "parameter_name",
                                      "actual_type",
                                      "expected_type",
                                      "verdict",
                                      "origin",
                                      "blame"};

    /* The "record" mode adds the count of each row. */
    if (record_mode) {
        SEXP n = PROTECT(Rf_allocVector(REALSXP, size));
        for (int i = 0; i < size; ++i)
            REAL(n)[i] = rows[i].second;
        columns.push_back(n);
        names.push_back("n");
    }

    SEXP df = PROTECT(create_data_frame(columns, names));

    UNPROTECT(columns.size() + 1);

    return df;
}
