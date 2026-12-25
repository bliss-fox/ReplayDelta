#pragma once

#include "replaydelta/adapters/orderbook/types.hpp"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>

namespace replaydelta::adapters::orderbook {

nlohmann::json to_json(const BuildMetadata& v);
bool from_json(const nlohmann::json& j, BuildMetadata& out, std::string& error);

nlohmann::json to_json(const SideConfig& v);
bool from_json(const nlohmann::json& j, SideConfig& out, std::string& error);

nlohmann::json to_json(const CaseManifest& v);
bool parse_case_manifest_json(const nlohmann::json& j,
                              const std::filesystem::path& base_dir,
                              CaseManifest& out,
                              std::string& error);
bool load_case_manifest(const std::filesystem::path& case_json_path,
                        CaseManifest& out,
                        std::string& error);

nlohmann::json to_json(const OrderCommand& v);
bool from_json(const nlohmann::json& j, OrderCommand& out, std::string& error);

nlohmann::json to_json(const TraceEvent& v);
bool from_json(const nlohmann::json& j, TraceEvent& out, std::string& error);

nlohmann::json to_json(const CommandEndMarker& v);
bool from_json(const nlohmann::json& j, CommandEndMarker& out, std::string& error);

nlohmann::json to_json(const RestingOrderEntry& v);
bool from_json(const nlohmann::json& j, RestingOrderEntry& out, std::string& error);

nlohmann::json to_json(const PriceLevelSnapshot& v);
bool from_json(const nlohmann::json& j, PriceLevelSnapshot& out, std::string& error);

nlohmann::json to_json(const StateSample& v);
bool from_json(const nlohmann::json& j, StateSample& out, std::string& error);

nlohmann::json to_json(const OrderAccounting& v);
nlohmann::json to_json(const UnknownSpan& v);
nlohmann::json to_json(const InvariantViolation& v);
nlohmann::json to_json(const InputDiff& v);
nlohmann::json to_json(const ObservableDiff& v);
nlohmann::json to_json(const SideRunMetadata& v);
nlohmann::json to_json(const AlignedSlot& v);
nlohmann::json to_json(const RepeatabilityConflict& v);
nlohmann::json to_json(const ReportModel& v);

} // namespace replaydelta::adapters::orderbook
