// In-memory background job registry (Chess.com downloads, sample loading and
// model training). Jobs report progress through a JSON object that the API
// polls at GET /api/jobs/:id.
#pragma once

#include <atomic>
#include <cstdint>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <nlohmann/json.hpp>
#include <string>
#include <vector>

namespace server {

struct Job {
  std::string id;
  std::string type;   // fetch | sample | training
  std::string state;  // running | completed | failed | cancelled
  nlohmann::json data = nlohmann::json::object();
  nlohmann::json result = nullptr;
  std::shared_ptr<std::atomic<bool>> cancelFlag = std::make_shared<std::atomic<bool>>(false);
  int64_t createdAtMs = 0;
  int64_t updatedAtMs = 0;
};

class JobManager {
 public:
  JobManager();
  std::shared_ptr<Job> create(const std::string& type);
  std::shared_ptr<Job> get(const std::string& id);
  std::vector<std::shared_ptr<Job>> list();

  // Merges fields into job.data (state/result are managed through finish()).
  void patch(const std::string& id, const nlohmann::json& fields);
  // Adds a message to the job's errors list (capped at 25).
  void addError(const std::string& id, const std::string& message);
  void finish(const std::string& id, const std::string& state, const nlohmann::json& result,
              const std::string& message = "");
  bool cancel(const std::string& id);
  nlohmann::json toJson(const Job& job);
  void clearFinished();

 private:
  std::mutex mu_;
  std::map<std::string, std::shared_ptr<Job>> jobs_;
  std::deque<std::string> order_;
};

}  // namespace server
