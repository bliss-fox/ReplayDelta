#pragma once

#include "replaydelta/adapters/orderbook/types.hpp"
#include "replaydelta/core/report/diff_report.hpp"

#include <filesystem>
#include <memory>
#include <string>

namespace replaydelta::adapters::orderbook {

class IOrderBookAdapter;

// Constructs standardized BuildMetadata for an OrderBook run.
BuildMetadata MakeOrderBookBuildMetadata(const SideConfig& cfg);

// Creates an OrderBook adapter instance from SideConfig ("liquibook_v2" or "reference_book").
std::unique_ptr<IOrderBookAdapter> CreateOrderBookAdapter(const SideConfig& cfg, std::string& error);

// Converts an OrderBook VerdictEngine ReportModel into the unified core::DiffReport (rd.report.v2).
replaydelta::core::DiffReport BridgeOrderBookReport(const ReportModel& ob_report,
                                                    const std::string& mode = "orderbook");

// Runs baseline & candidate in-process for a CaseManifest JSON, evaluates invariants & alignment,
// and returns the unified DiffReport (returns false only on preflight/config/IO error -> exit 2).
bool CompareOrderBookCase(const std::filesystem::path& case_json_path,
                          replaydelta::core::DiffReport& out_report,
                          std::string& error);

// Runs dependency-aware ddmin reduction in-process on an OrderBook case, writes a directly
// runnable reduced_case.json + reduced_input.mcap into out_dir, and re-verifies reproduction.
bool ReduceOrderBookCase(const std::filesystem::path& case_json_path,
                         const std::filesystem::path& out_dir,
                         replaydelta::core::DiffReport& out_report,
                         std::string& error);

} // namespace replaydelta::adapters::orderbook
