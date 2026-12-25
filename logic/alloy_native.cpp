#include <pybind11/pybind11.h>
#include <pybind11/stl.h>

#include <Highs.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <numeric>
#include <stdexcept>
#include <string>
#include <tuple>
#include <utility>
#include <vector>

namespace py = pybind11;

namespace {

constexpr double kInfinity = std::numeric_limits<double>::infinity();
constexpr double kCrucibleCapacity = 4608.0;
constexpr double kTolerance = 1e-12;

class InfeasibleModelError : public std::invalid_argument {
public:
    using std::invalid_argument::invalid_argument;
};

struct PercentageRange {
    double minimum;
    double maximum;
};

struct ComponentValue {
    double minimum;
    double maximum;
    double value;
};

py::dict dict_or_empty(const py::object& value) {
    if (value.is_none()) {
        return py::dict();
    }
    if (!py::isinstance<py::dict>(value)) {
        throw std::invalid_argument("Expected a dictionary");
    }
    return py::reinterpret_borrow<py::dict>(value);
}

double number_or(const py::dict& values, const char* key, double fallback) {
    py::str name(key);
    if (!values.contains(name)) {
        return fallback;
    }
    return py::cast<double>(values[name]);
}

py::dict components_for(const py::dict& alloys, const std::string& alloy_name) {
    py::str name(alloy_name);
    if (!alloys.contains(name)) {
        throw std::invalid_argument("Alloy not found: " + alloy_name);
    }
    py::dict alloy = py::cast<py::dict>(alloys[name]);
    return py::cast<py::dict>(alloy["components"]);
}

std::vector<std::string> ordered_names(const py::dict& mapping) {
    std::vector<std::string> names;
    names.reserve(mapping.size());
    for (auto item : mapping) {
        names.push_back(py::cast<std::string>(item.first));
    }
    return names;
}

std::vector<PercentageRange> recipe_ranges_for(const py::dict& components,
                                                const std::vector<std::string>& names) {
    std::vector<PercentageRange> ranges;
    double minimum_total = 0;
    double maximum_total = 0;
    ranges.reserve(names.size());
    for (const auto& name : names) {
        py::dict data = py::cast<py::dict>(components[py::str(name)]);
        const double minimum = number_or(data, "min", 0) / 100.0;
        const double maximum = number_or(data, "max", 0) / 100.0;
        if (minimum < 0 || maximum < 0 || minimum > maximum) {
            throw std::invalid_argument("Invalid percentage limits for " + name);
        }
        ranges.push_back({minimum, maximum});
        minimum_total += minimum;
        maximum_total += maximum;
    }
    if (minimum_total > 1) {
        throw std::invalid_argument(
            "Recipe impossible: sum of minimum percentages exceeds 100%");
    }
    if (maximum_total < 1) {
        throw std::invalid_argument(
            "Recipe impossible: sum of maximum percentages is below 100%");
    }
    return ranges;
}

std::vector<ComponentValue> effective_values(
    const py::dict& components, const std::vector<std::string>& names,
    const py::dict& absolute_limits, const py::dict& priorities, double amount) {
    std::vector<ComponentValue> values;
    values.reserve(names.size());
    for (const auto& name : names) {
        py::dict data = py::cast<py::dict>(components[py::str(name)]);
        double minimum = number_or(data, "min", 0) / 100.0;
        double maximum = number_or(data, "max", 0) / 100.0;
        if (minimum < 0 || maximum < 0 || minimum > maximum) {
            throw std::invalid_argument("Invalid percentage limits for " + name);
        }

        if (absolute_limits.contains(py::str(name))) {
            py::object raw_limits = absolute_limits[py::str(name)];
            if (!py::isinstance<py::dict>(raw_limits)) {
                throw std::invalid_argument(
                    "Absolute limits for " + name + " must be a dictionary");
            }
            py::dict limits = py::cast<py::dict>(raw_limits);
            const double absolute_minimum = number_or(limits, "min", 0) / amount;
            const double absolute_maximum = number_or(limits, "max", amount) / amount;
            if (absolute_minimum < 0 || absolute_maximum < 0) {
                throw std::invalid_argument(
                    "Absolute limits for " + name + " cannot be negative");
            }
            if (absolute_minimum > absolute_maximum) {
                throw std::invalid_argument(
                    "Absolute minimum for " + name + " exceeds its maximum");
            }
            minimum = std::max(minimum, absolute_minimum);
            maximum = std::min(maximum, absolute_maximum);
            if (minimum > maximum) {
                throw std::invalid_argument(
                    "Absolute limits for " + name +
                    " contradict percentage limits");
            }
        }

        double priority = 0;
        if (priorities.contains(py::str(name))) {
            priority = py::cast<double>(priorities[py::str(name)]);
        }
        if (priority < -1 || priority > 1) {
            throw std::invalid_argument(
                name + "'s priority must be between -1.0 and 1.0");
        }
        values.push_back(
            {minimum, maximum,
             minimum + (maximum - minimum) * (priority + 1.0) / 2.0});
    }
    return values;
}

void normalize_values(std::vector<ComponentValue>& values) {
    std::vector<bool> active(values.size(), true);
    while (std::any_of(active.begin(), active.end(), [](bool value) { return value; })) {
        double total = 0;
        double active_total = 0;
        for (size_t index = 0; index < values.size(); ++index) {
            total += values[index].value;
            if (active[index]) {
                active_total += values[index].value;
            }
        }
        const double difference = 1.0 - total;
        if (std::abs(difference) < kTolerance) {
            return;
        }
        if (active_total <= 0) {
            throw std::runtime_error("Failed to normalize the composition.");
        }

        const double factor = (active_total + difference) / active_total;
        bool fixed = false;
        for (size_t index = 0; index < values.size(); ++index) {
            if (!active[index]) {
                continue;
            }
            const double candidate = values[index].value * factor;
            if (candidate < values[index].minimum) {
                values[index].value = values[index].minimum;
                active[index] = false;
                fixed = true;
            } else if (candidate > values[index].maximum) {
                values[index].value = values[index].maximum;
                active[index] = false;
                fixed = true;
            } else {
                values[index].value = candidate;
            }
        }
        if (!fixed) {
            return;
        }
    }
    throw std::runtime_error("Failed to find a valid composition.");
}

py::tuple calculate_alloy(const py::dict& alloys, const std::string& alloy_name,
                          double amount, const py::dict& priorities,
                          const py::object& raw_absolute_limits) {
    if (amount <= 0) {
        throw std::invalid_argument("Amount must be greater than 0");
    }
    const py::dict components = components_for(alloys, alloy_name);
    const auto names = ordered_names(components);
    const py::dict absolute_limits = dict_or_empty(raw_absolute_limits);
    std::vector<std::string> unknown_limits;
    for (auto item : absolute_limits) {
        const std::string name = py::cast<std::string>(item.first);
        if (!components.contains(py::str(name))) {
            unknown_limits.push_back(name);
        }
    }
    if (!unknown_limits.empty()) {
        std::sort(unknown_limits.begin(), unknown_limits.end());
        std::string names;
        for (const auto& name : unknown_limits) {
            if (!names.empty()) {
                names += ", ";
            }
            names += name;
        }
        throw std::invalid_argument(
            "Absolute limits specified for unknown components: " + names);
    }

    auto values = effective_values(components, names, absolute_limits, priorities, amount);
    double minimum_total = 0;
    double maximum_total = 0;
    for (const auto& value : values) {
        minimum_total += value.minimum;
        maximum_total += value.maximum;
    }
    if (minimum_total > 1) {
        throw std::invalid_argument(
            "Recipe impossible: sum of mins " + std::to_string(minimum_total * 100.0) +
            "%");
    }
    if (maximum_total < 1) {
        throw std::invalid_argument(
            "Recipe impossible: sum of maxes " + std::to_string(maximum_total * 100.0) +
            "%");
    }

    normalize_values(values);
    double total = 0;
    py::dict contributions;
    py::list percentages;
    for (size_t index = 0; index < values.size(); ++index) {
        total += values[index].value;
        contributions[py::str(names[index])] =
            std::nearbyint(amount * values[index].value);
        percentages.append(std::nearbyint(values[index].value * 100.0));
    }
    if (std::abs(total - 1.0) > 1e-9) {
        throw std::runtime_error("Failed to normalize the composition.");
    }
    return py::make_tuple(contributions, percentages);
}

py::dict exposed_recipe_ranges(const py::dict& components) {
    const auto names = ordered_names(components);
    const auto ranges = recipe_ranges_for(components, names);
    py::dict result;
    for (size_t index = 0; index < names.size(); ++index) {
        result[py::str(names[index])] =
            py::make_tuple(ranges[index].minimum, ranges[index].maximum);
    }
    return result;
}

py::dict get_components(const py::dict& alloys, const std::string& alloy_name) {
    return components_for(alloys, alloy_name);
}

struct Variable {
    double lower = 0;
    double upper = kInfinity;
    bool integer = true;
};

struct Constraint {
    std::vector<std::pair<int, double>> entries;
    double lower;
    double upper;
};

using Expression = std::vector<std::pair<int, double>>;

Expression add_expressions(const Expression& first, const Expression& second,
                           double second_scale = 1.0) {
    Expression result = first;
    result.reserve(first.size() + second.size());
    for (const auto& entry : second) {
        result.emplace_back(entry.first, entry.second * second_scale);
    }
    return result;
}

Expression scale_expression(const Expression& expression, double scale) {
    Expression result;
    result.reserve(expression.size());
    for (const auto& entry : expression) {
        result.emplace_back(entry.first, entry.second * scale);
    }
    return result;
}

struct MilpModel {
    std::vector<Variable> variables;
    std::vector<Constraint> constraints;

    int add_variable(double upper, bool integer = true) {
        const int index = static_cast<int>(variables.size());
        variables.push_back({0, upper, integer});
        return index;
    }

    void add_constraint(Expression entries, double lower, double upper) {
        constraints.push_back({std::move(entries), lower, upper});
    }

    std::vector<double> solve(const std::vector<double>& objective,
                              const std::string& error_message) const {
        HighsModel model;
        HighsLp& lp = model.lp_;
        lp.num_col_ = static_cast<HighsInt>(variables.size());
        lp.num_row_ = static_cast<HighsInt>(constraints.size());
        lp.sense_ = ObjSense::kMinimize;
        lp.offset_ = 0;
        lp.col_cost_ = objective;
        lp.col_lower_.reserve(variables.size());
        lp.col_upper_.reserve(variables.size());
        lp.integrality_.reserve(variables.size());
        for (const auto& variable : variables) {
            lp.col_lower_.push_back(variable.lower);
            lp.col_upper_.push_back(variable.upper);
            lp.integrality_.push_back(variable.integer ? HighsVarType::kInteger
                                                       : HighsVarType::kContinuous);
        }

        lp.row_lower_.reserve(constraints.size());
        lp.row_upper_.reserve(constraints.size());
        for (const auto& constraint : constraints) {
            lp.row_lower_.push_back(constraint.lower);
            lp.row_upper_.push_back(constraint.upper);
        }

        std::vector<std::map<int, double>> columns(variables.size());
        for (size_t row = 0; row < constraints.size(); ++row) {
            for (const auto& entry : constraints[row].entries) {
                columns.at(static_cast<size_t>(entry.first))[static_cast<int>(row)] +=
                    entry.second;
            }
        }
        lp.a_matrix_.format_ = MatrixFormat::kColwise;
        lp.a_matrix_.num_col_ = lp.num_col_;
        lp.a_matrix_.num_row_ = lp.num_row_;
        lp.a_matrix_.start_.clear();
        lp.a_matrix_.start_.reserve(variables.size() + 1);
        lp.a_matrix_.start_.push_back(0);
        for (const auto& column : columns) {
            for (const auto& entry : column) {
                if (std::abs(entry.second) > 0) {
                    lp.a_matrix_.index_.push_back(static_cast<HighsInt>(entry.first));
                    lp.a_matrix_.value_.push_back(entry.second);
                }
            }
            lp.a_matrix_.start_.push_back(
                static_cast<HighsInt>(lp.a_matrix_.index_.size()));
        }

        Highs highs;
        highs.setOptionValue("output_flag", false);
        highs.setOptionValue("time_limit", 10.0);
        const char* requested_parallel = std::getenv("ALLOY_HIGHS_PARALLEL");
        const std::string parallel_mode =
            requested_parallel ? requested_parallel : "on";
        if (parallel_mode != "on" && parallel_mode != "off") {
            throw std::invalid_argument(
                "ALLOY_HIGHS_PARALLEL must be 'on' or 'off'");
        }
        if (highs.setOptionValue("parallel", parallel_mode) != HighsStatus::kOk) {
            throw std::runtime_error("HiGHS rejected the requested parallel mode");
        }
        if (const char* requested_threads = std::getenv("ALLOY_HIGHS_THREADS")) {
            const std::string value(requested_threads);
            size_t parsed = 0;
            int thread_count = 0;
            try {
                thread_count = std::stoi(value, &parsed);
            } catch (const std::invalid_argument&) {
                throw std::invalid_argument(
                    "ALLOY_HIGHS_THREADS must be a positive integer");
            } catch (const std::out_of_range&) {
                throw std::invalid_argument(
                    "ALLOY_HIGHS_THREADS must be a positive integer");
            }
            if (parsed != value.size() || thread_count < 1) {
                throw std::invalid_argument(
                    "ALLOY_HIGHS_THREADS must be a positive integer");
            }
            if (highs.setOptionValue("threads", thread_count) != HighsStatus::kOk) {
                throw std::runtime_error("HiGHS rejected the requested thread count");
            }
        }
        const HighsStatus pass_status = highs.passModel(model);
        if (pass_status == HighsStatus::kError) {
            throw std::runtime_error("HiGHS failed to load the MILP model");
        }
        HighsStatus run_status;
        {
            py::gil_scoped_release release;
            run_status = highs.run();
        }
        if (run_status == HighsStatus::kError) {
            throw std::runtime_error("HiGHS failed while solving the MILP model");
        }
        const HighsModelStatus model_status = highs.getModelStatus();
        if (model_status == HighsModelStatus::kInfeasible) {
            throw InfeasibleModelError(error_message);
        }
        if (model_status != HighsModelStatus::kOptimal) {
            throw std::runtime_error(
                "HiGHS did not prove an optimal solution (model status " +
                std::to_string(static_cast<int>(model_status)) + ")");
        }
        const auto solution = highs.getSolution().col_value;
        for (size_t row = 0; row < constraints.size(); ++row) {
            double value = 0;
            for (const auto& entry : constraints[row].entries) {
                value += entry.second *
                         solution.at(static_cast<size_t>(entry.first));
            }
            const double tolerance = 1e-6 * std::max(1.0, std::abs(value));
            if (value < constraints[row].lower - tolerance ||
                value > constraints[row].upper + tolerance) {
                throw std::runtime_error(
                    "HiGHS returned a solution violating constraint " +
                    std::to_string(row) + " (value " + std::to_string(value) +
                    ", bounds " + std::to_string(constraints[row].lower) + " .. " +
                    std::to_string(constraints[row].upper) + ")");
            }
        }
        return solution;
    }
};

class CompositionModel {
public:
    explicit CompositionModel(std::vector<std::string> component_names)
        : names(std::move(component_names)) {
        for (const auto& name : names) {
            component_entries.emplace(name, Expression{});
            usage_entries.emplace(name, std::vector<std::pair<std::string, int>>{});
        }
    }

    int add_component_variable(const std::string& name, double coefficient,
                               double upper, const std::string& usage_label = "") {
        const int index = model.add_variable(upper);
        component_entries[name].emplace_back(index, coefficient);
        if (!usage_label.empty()) {
            usage_entries[name].emplace_back(usage_label, index);
        }
        return index;
    }

    int add_auxiliary_variable(double upper) {
        return model.add_variable(upper, false);
    }

    void add_priority_deviations(const py::dict& targets,
                                 std::vector<int>& deviation_variables) {
        for (auto item : targets) {
            const std::string name = py::cast<std::string>(item.first);
            const double target = py::cast<double>(item.second);
            const int deviation = add_auxiliary_variable(target);
            deviation_variables.push_back(deviation);
            Expression first = add_expressions(component_entries.at(name),
                                               {{deviation, -1}});
            Expression second =
                add_expressions(scale_expression(component_entries.at(name), -1),
                                {{deviation, -1}});
            model.add_constraint(std::move(first), -kInfinity, target);
            model.add_constraint(std::move(second), -kInfinity, -target);
        }
    }

    void add_balance_deviations(const py::dict& targets,
                                std::vector<int>& balance_variables) {
        const auto target_names = ordered_names(targets);
        double total_target = 0;
        for (const auto& name : target_names) {
            total_target += py::cast<double>(targets[py::str(name)]);
        }
        for (size_t first = 0; first < target_names.size(); ++first) {
            for (size_t second = first + 1; second < target_names.size(); ++second) {
                const double first_target =
                    py::cast<double>(targets[py::str(target_names[first])]);
                const double second_target =
                    py::cast<double>(targets[py::str(target_names[second])]);
                if (first_target != second_target) {
                    continue;
                }
                const int balance = add_auxiliary_variable(total_target);
                balance_variables.push_back(balance);
                const Expression difference =
                    add_expressions(component_entries.at(target_names[first]),
                                    component_entries.at(target_names[second]), -1);
                model.add_constraint(add_expressions(difference, {{balance, -1}}),
                                     -kInfinity, 0);
                model.add_constraint(
                    add_expressions(scale_expression(difference, -1),
                                    {{balance, -1}}),
                    -kInfinity, 0);
            }
        }
    }

    void add_component(const std::string& name, const py::dict& raw_limits,
                       const py::dict& absolute_limits,
                       const py::object& minimum_amount) {
        const double count_121 = number_or(raw_limits, "121", 0);
        const double count_144 =
            raw_limits.contains("144") && raw_limits["144"].is_none()
                ? unlimited_144_count(absolute_limits, minimum_amount)
                : number_or(raw_limits, "144", 0);
        validate_batch_counts(name, count_121, count_144);
        const bool split = raw_limits.contains("split")
                               ? py::cast<bool>(raw_limits["split"])
                               : false;
        if (split) {
            add_split_batches(name, count_121, count_144);
        } else {
            add_component_variable(name, 121, count_121, "121");
            add_component_variable(name, 144, count_144, "144");
        }
    }

    void add_recipe_constraints(
        const std::vector<PercentageRange>& ranges,
        const py::dict& absolute_limits, const py::object& minimum_amount) {
        finish_rows();
        for (size_t index = 0; index < names.size(); ++index) {
            const auto& name = names[index];
            const auto& range = ranges[index];
            model.add_constraint(
                add_expressions(scale_expression(total_row, range.minimum),
                                component_rows[index], -1),
                -kInfinity, 0);
            model.add_constraint(
                add_expressions(component_rows[index],
                                scale_expression(total_row, range.maximum), -1),
                -kInfinity, 0);
            if (absolute_limits.contains(py::str(name))) {
                py::object raw = absolute_limits[py::str(name)];
                if (!py::isinstance<py::dict>(raw)) {
                    throw std::invalid_argument(
                        "Absolute limits for " + name + " must be a dictionary");
                }
                py::dict limits = py::cast<py::dict>(raw);
                if (limits.contains("min")) {
                    model.add_constraint(component_rows[index],
                                         py::cast<double>(limits["min"]), kInfinity);
                }
                if (limits.contains("max")) {
                    model.add_constraint(component_rows[index], -kInfinity,
                                         py::cast<double>(limits["max"]));
                }
            }
        }
        if (!minimum_amount.is_none()) {
            const double amount = py::cast<double>(minimum_amount);
            if (amount <= 0) {
                throw std::invalid_argument("Target amount must be greater than 0");
            }
            model.add_constraint(total_row, amount, kInfinity);
        }
    }

    void constrain_total(double total) {
        model.add_constraint(total_row, total, total);
    }

    std::vector<double> solve(const std::vector<double>& objective,
                              const std::string& error_message) const {
        return model.solve(objective, error_message);
    }

    const Expression& total_expression() const {
        return total_row;
    }

    const std::vector<Expression>& component_expressions() const {
        return component_rows;
    }

    py::dict usage(const std::vector<double>& solution) const {
        py::dict result;
        for (const auto& name : names) {
            py::dict entries;
            for (const auto& entry : usage_entries.at(name)) {
                const int count = static_cast<int>(std::nearbyint(solution.at(entry.second)));
                if (count) {
                    entries[py::str(entry.first)] = count;
                }
            }
            result[py::str(name)] = std::move(entries);
        }
        return result;
    }

    std::vector<std::string> names;
    MilpModel model;

private:
    std::map<std::string, Expression> component_entries;
    std::map<std::string, std::vector<std::pair<std::string, int>>> usage_entries;
    std::vector<Expression> component_rows;
    Expression total_row;

    void add_split_batches(const std::string& name, double count_121,
                           double count_144) {
        const int whole_121 =
            add_component_variable(name, 121, count_121, "121 whole");
        const int whole_144 =
            add_component_variable(name, 144, count_144, "144 whole");
        const int split_121_13 = add_component_variable(name, 0, count_121);
        const int split_121_20 = add_component_variable(name, 0, count_121);
        const int split_144_16 = add_component_variable(name, 0, count_144);
        const int split_144_36 = add_component_variable(name, 0, count_144);
        const std::vector<std::tuple<double, double, int, double>> pieces = {
            {13, count_121 * 9, split_121_13, 9},
            {20, count_121 * 4, split_121_20, 4},
            {16, count_144 * 9, split_144_16, 9},
            {36, count_144 * 4, split_144_36, 4},
        };
        for (const auto& piece : pieces) {
            const double size = std::get<0>(piece);
            const double limit = std::get<1>(piece);
            const int source = std::get<2>(piece);
            const double pieces_per_batch = std::get<3>(piece);
            const int index = add_component_variable(
                name, size, limit, "Piece " + std::to_string(static_cast<int>(size)));
            model.add_constraint({{index, 1}, {source, -pieces_per_batch}},
                                 -kInfinity, 0);
        }
        model.add_constraint(
            {{split_121_13, 1}, {split_121_20, 1}, {whole_121, 1}},
            0, count_121);
        model.add_constraint(
            {{split_144_16, 1}, {split_144_36, 1}, {whole_144, 1}},
            0, count_144);
    }

    void finish_rows() {
        component_rows.clear();
        for (const auto& name : names) {
            component_rows.push_back(component_entries.at(name));
        }
        total_row.clear();
        for (const auto& row : component_rows) {
            total_row = add_expressions(total_row, row);
        }
    }

    static void validate_batch_counts(const std::string& name, double count_121,
                                      double count_144) {
        for (double value : {count_121, count_144}) {
            if (!std::isfinite(value) || value < 0 || value != std::floor(value)) {
                throw std::invalid_argument(
                    "Batch counts for " + name + " must be non-negative integers");
            }
        }
    }

    static double unlimited_144_count(const py::dict& absolute_limits,
                                      const py::object& minimum_amount) {
        double maximum_total = 0;
        bool has_finite_maximum = false;
        for (auto item : absolute_limits) {
            if (!py::isinstance<py::dict>(item.second)) {
                continue;
            }
            py::dict values = py::cast<py::dict>(item.second);
            if (values.contains("max") && !values["max"].is_none()) {
                maximum_total += py::cast<double>(values["max"]);
                has_finite_maximum = true;
            }
        }
        if (minimum_amount.is_none() && !has_finite_maximum) {
            throw std::invalid_argument(
                "Maximum amount is unbounded: enter a target or absolute maximum");
        }
        if (!minimum_amount.is_none()) {
            return std::ceil(py::cast<double>(minimum_amount) / 144.0) + 10;
        }
        return std::ceil(maximum_total / 144.0) + 1;
    }
};

double expression_value(const Expression& expression,
                        const std::vector<double>& solution) {
    double value = 0;
    for (const auto& entry : expression) {
        value += entry.second * solution.at(static_cast<size_t>(entry.first));
    }
    return value;
}

py::dict validate_priorities(const std::vector<std::string>& names,
                             const py::object& raw_priorities) {
    if (raw_priorities.is_none()) {
        return py::dict();
    }
    if (!py::isinstance<py::dict>(raw_priorities)) {
        throw std::invalid_argument("Priorities must be a dictionary");
    }
    py::dict priorities = py::cast<py::dict>(raw_priorities);
    std::vector<std::string> unknown_names;
    for (auto item : priorities) {
        const std::string name = py::cast<std::string>(item.first);
        if (std::find(names.begin(), names.end(), name) == names.end()) {
            unknown_names.push_back(name);
        }
    }
    if (!unknown_names.empty()) {
        std::sort(unknown_names.begin(), unknown_names.end());
        std::string unknown;
        for (const auto& name : unknown_names) {
            if (!unknown.empty()) {
                unknown += ", ";
            }
            unknown += name;
        }
        throw std::invalid_argument(
            "Priorities specified for unknown components: " + unknown);
    }
    py::dict validated;
    for (const auto& name : names) {
        double priority = 0;
        if (priorities.contains(py::str(name))) {
            py::object value = priorities[py::str(name)];
            if (!py::isinstance<py::int_>(value) &&
                !py::isinstance<py::float_>(value)) {
                throw std::invalid_argument(
                    name + "'s priority must be between -1.0 and 1.0");
            }
            priority = py::cast<double>(value);
        }
        if (priority < -1 || priority > 1) {
            throw std::invalid_argument(
                name + "'s priority must be between -1.0 and 1.0");
        }
        validated[py::str(name)] = priority;
    }
    return validated;
}

CompositionModel build_composition_model(
    const std::vector<std::string>& names, const py::dict& batch_limits,
    const py::dict& absolute_limits, const py::object& minimum_amount) {
    CompositionModel model(names);
    for (const auto& name : names) {
        py::dict limits;
        if (batch_limits.contains(py::str(name)) &&
            py::isinstance<py::dict>(batch_limits[py::str(name)])) {
            limits = py::cast<py::dict>(batch_limits[py::str(name)]);
        }
        model.add_component(name, limits, absolute_limits, minimum_amount);
    }
    return model;
}

py::tuple calculate_max_composition_amount(
    const py::dict& alloys, const std::string& alloy_name,
    const py::object& raw_absolute_limits, const py::dict& batch_limits,
    const py::object& minimum_amount, bool return_usage,
    const py::object& raw_priorities) {
    const py::dict components = components_for(alloys, alloy_name);
    const auto names = ordered_names(components);
    const auto ranges = recipe_ranges_for(components, names);
    const py::dict absolute_limits = dict_or_empty(raw_absolute_limits);
    CompositionModel model =
        build_composition_model(names, batch_limits, absolute_limits, minimum_amount);
    model.add_recipe_constraints(ranges, absolute_limits, minimum_amount);

    std::vector<double> primary_objective(model.model.variables.size(), 0);
    const double objective_scale = minimum_amount.is_none() ? -1.0 : 1.0;
    for (const auto& entry : model.total_expression()) {
        primary_objective[static_cast<size_t>(entry.first)] +=
            objective_scale * entry.second;
    }
    const std::vector<double> primary_solution = model.solve(
        primary_objective, "Recipe cannot be produced with the selected batches.");

    const py::dict priorities = validate_priorities(names, raw_priorities);
    std::vector<double> solution = primary_solution;
    if (!raw_priorities.is_none()) {
        const double total = expression_value(model.total_expression(), primary_solution);
        const auto target_result =
            calculate_alloy(alloys, alloy_name, total, priorities, absolute_limits);
        const py::dict target_contributions =
            py::cast<py::dict>(target_result[0]);

        model = build_composition_model(names, batch_limits, absolute_limits,
                                        minimum_amount);
        std::vector<int> deviation_variables;
        std::vector<int> balance_variables;
        model.add_priority_deviations(target_contributions, deviation_variables);
        model.add_balance_deviations(target_contributions, balance_variables);
        model.add_recipe_constraints(ranges, absolute_limits, minimum_amount);
        model.constrain_total(total);

        std::vector<double> preference_objective(model.model.variables.size(), 0);
        for (int variable : deviation_variables) {
            preference_objective[static_cast<size_t>(variable)] = 1;
        }
        for (int variable : balance_variables) {
            preference_objective[static_cast<size_t>(variable)] = total + 1;
        }
        solution = model.solve(
            preference_objective,
            "Recipe cannot be optimized for the selected priorities.");
    }

    py::dict contributions;
    double total_amount = 0;
    for (size_t index = 0; index < names.size(); ++index) {
        const double component_amount = std::nearbyint(std::max(
            0.0, expression_value(model.component_expressions()[index], solution)));
        contributions[py::str(names[index])] = component_amount;
        total_amount += component_amount;
    }
    total_amount = std::nearbyint(total_amount);
    if (!return_usage) {
        return py::make_tuple(total_amount, contributions);
    }
    return py::make_tuple(total_amount, contributions, model.usage(solution));
}

struct BatchGroup {
    double size;
    std::string component;
    int count;
};

py::dict expand_batch_usage(const py::dict& usage) {
    py::dict inventory;
    for (auto item : usage) {
        const std::string component = py::cast<std::string>(item.first);
        py::dict entries = py::cast<py::dict>(item.second);
        py::list batches;
        for (auto entry : entries) {
            const std::string label = py::cast<std::string>(entry.first);
            const int count = py::cast<int>(entry.second);
            if (label == "Independent") {
                continue;
            }
            std::string size;
            int multiplier = 1;
            if (label.rfind("Batch ", 0) == 0) {
                size = label.substr(6);
            } else if (label == "121" || label == "144" ||
                       label == "121 whole" || label == "144 whole") {
                size = label.substr(0, 3);
            } else if (label.rfind("Piece ", 0) == 0) {
                size = label.substr(6);
            } else {
                const size_t arrow = label.find("->");
                if (arrow == std::string::npos) {
                    continue;
                }
                const std::string tail = label.substr(arrow + 2);
                const size_t x = tail.find('x');
                if (x == std::string::npos) {
                    throw std::invalid_argument("Invalid batch usage label: " + label);
                }
                size = tail.substr(0, x);
                multiplier = std::stoi(tail.substr(x + 1));
            }
            const double batch_size = std::stod(size);
            for (int index = 0; index < count * multiplier; ++index) {
                batches.append(batch_size);
            }
        }
        inventory[py::str(component)] = std::move(batches);
    }
    return inventory;
}

std::vector<BatchGroup> group_batches(const py::dict& batch_inventory) {
    std::vector<BatchGroup> groups;
    for (auto item : batch_inventory) {
        const std::string component = py::cast<std::string>(item.first);
        py::sequence sizes = py::cast<py::sequence>(item.second);
        for (auto raw_size : sizes) {
            const double size = py::cast<double>(raw_size);
            auto found = std::find_if(
                groups.begin(), groups.end(), [&](const BatchGroup& group) {
                    return group.size == size && group.component == component;
                });
            if (found == groups.end()) {
                groups.push_back({size, component, 1});
            } else {
                ++found->count;
            }
        }
    }
    return groups;
}

py::object pack_batches_into_crucibles(const py::dict& batch_inventory,
                                      const py::dict& percentages,
                                      double capacity) {
    if (capacity <= 0) {
        throw std::invalid_argument("Crucible capacity must be greater than 0");
    }
    const auto groups = group_batches(batch_inventory);
    if (groups.empty()) {
        return py::list();
    }
    if (std::any_of(groups.begin(), groups.end(),
                    [capacity](const BatchGroup& group) {
                        return group.size > capacity;
                    })) {
        throw std::invalid_argument("A metal batch exceeds crucible capacity");
    }

    double total_amount = 0;
    double smallest_batch = kInfinity;
    for (const auto& group : groups) {
        total_amount += group.size * group.count;
        smallest_batch = std::min(smallest_batch, group.size);
    }
    const int minimum_loads =
        static_cast<int>(std::ceil(total_amount / capacity));
    const int maximum_loads = std::accumulate(
        groups.begin(), groups.end(), 0,
        [](int count, const BatchGroup& group) { return count + group.count; });
    const auto names = ordered_names(percentages);
    std::vector<PercentageRange> ranges;
    ranges.reserve(names.size());
    for (const auto& name : names) {
        py::tuple range = py::cast<py::tuple>(percentages[py::str(name)]);
        ranges.push_back({py::cast<double>(range[0]), py::cast<double>(range[1])});
    }

    for (int load_count = minimum_loads; load_count <= maximum_loads; ++load_count) {
        MilpModel model;
        const int group_count = static_cast<int>(groups.size());
        const int variable_count = group_count * load_count;
        std::vector<double> objective(variable_count, 0);

        for (const auto& group : groups) {
            std::vector<int> assigned;
            for (int load = 0; load < load_count; ++load) {
                const int index = model.add_variable(group.count);
                assigned.push_back(index);
            }
            Expression row;
            for (int index : assigned) {
                row.emplace_back(index, 1);
            }
            model.add_constraint(std::move(row), group.count, group.count);
        }

        for (int load = 0; load < load_count; ++load) {
            Expression total_row;
            std::vector<Expression> component_rows(names.size());
            for (size_t group_index = 0; group_index < groups.size(); ++group_index) {
                const int variable = static_cast<int>(group_index) * load_count + load;
                const auto& group = groups[group_index];
                total_row.emplace_back(variable, group.size);
                const auto component = std::find(names.begin(), names.end(),
                                                 group.component);
                if (component != names.end()) {
                    const size_t component_index =
                        static_cast<size_t>(component - names.begin());
                    component_rows[component_index].emplace_back(variable, group.size);
                }
            }

            model.add_constraint(total_row, -kInfinity, capacity);
            model.add_constraint(total_row, smallest_batch, kInfinity);

            for (size_t index = 0; index < names.size(); ++index) {
                const Expression lower =
                    add_expressions(scale_expression(total_row, ranges[index].minimum),
                                    component_rows[index], -1);
                const Expression upper =
                    add_expressions(component_rows[index],
                                    scale_expression(total_row, ranges[index].maximum),
                                    -1);
                model.add_constraint(lower, -kInfinity, 0);
                model.add_constraint(upper, -kInfinity, 0);
            }

        }

        try {
            const auto solution = model.solve(
                objective, "Cannot form crucible loads that satisfy alloy percentages");
            // Candidates are tested in increasing order, so a feasible candidate
            // cannot contain an empty load without a smaller candidate succeeding.
            py::list loads;
            for (int load = 0; load < load_count; ++load) {
                py::dict metals;
                double load_total = 0;
                for (size_t group_index = 0; group_index < groups.size(); ++group_index) {
                    const int variable = static_cast<int>(group_index) * load_count + load;
                    const int count =
                        static_cast<int>(std::nearbyint(solution[variable]));
                    if (!count) {
                        continue;
                    }
                    const auto& group = groups[group_index];
                    py::str name(group.component);
                    if (!metals.contains(name)) {
                        metals[name] = py::dict();
                    }
                    py::dict by_size = py::cast<py::dict>(metals[name]);
                    py::float_ size(group.size);
                    const int previous =
                        by_size.contains(size) ? py::cast<int>(by_size[size]) : 0;
                    by_size[size] = previous + count;
                    load_total += group.size * count;
                }
                py::dict load_data;
                load_data["total"] = std::nearbyint(load_total);
                load_data["metals"] = std::move(metals);
                loads.append(std::move(load_data));
            }
            return loads;
        } catch (const InfeasibleModelError&) {
            if (load_count == maximum_loads) {
                throw std::invalid_argument(
                    "Cannot form crucible loads that satisfy alloy percentages");
            }
        }
    }
    throw std::invalid_argument(
        "Cannot form crucible loads that satisfy alloy percentages");
}

}  // namespace

PYBIND11_MODULE(_alloy_native, module) {
    module.doc() = "Native alloy calculation and MILP routines";
    module.def("recipe_ranges", &exposed_recipe_ranges);
    module.def("get_components", &get_components);
    module.def("calculate_alloy", &calculate_alloy, py::arg("alloys"),
               py::arg("alloy_name"), py::arg("amount"), py::arg("priorities"),
               py::arg("absolute_limits") = py::none());
    module.def("calculate_max_composition_amount",
               &calculate_max_composition_amount, py::arg("alloys"),
               py::arg("alloy_name"), py::arg("absolute_limits"),
               py::arg("batch_limits"), py::arg("minimum_amount") = py::none(),
               py::arg("return_usage") = false,
               py::arg("priorities") = py::none());
    module.def("expand_batch_usage", &expand_batch_usage);
    module.def("pack_batches_into_crucibles", &pack_batches_into_crucibles,
               py::arg("batch_inventory"), py::arg("percentages"),
               py::arg("capacity") = kCrucibleCapacity);
}
