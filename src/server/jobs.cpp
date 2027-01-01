#include "server/jobs.hpp"

#include "util/util.hpp"

namespace server {

JobManager::JobManager() = default;

std::shared_ptr<Job> JobManager::create(const std::string& type) {
  std::lock_guard<std::mutex> lock(mu_);
  auto job = std::make_shared<Job>();
  job->id = "job_" + util::randomHex(8);
  job->type = type;
  job->state = "running";
  job->createdAtMs = job->updatedAtMs = util::nowMs();
  job->data = nlohmann::json{{"phase", "starting"}, {"message", "Starting..."}, {"progress", 0},
                             {"errors", nlohmann::json::array()}, {"checkpoints", nlohmann::json::array()}};
  jobs_[job->id] = job;
  order_.push_back(job->id);
  while (order_.size() > 80) {
    std::string old = order_.front();
    order_.pop_front();
    auto it = jobs_.find(old);
    if (it != jobs_.end() && it->second->state != "running") jobs_.erase(it);
  }
  return job;
}

std::shared_ptr<Job> JobManager::get(const std::string& id) {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = jobs_.find(id);
  return it == jobs_.end() ? nullptr : it->second;
}

std::vector<std::shared_ptr<Job>> JobManager::list() {
  std::lock_guard<std::mutex> lock(mu_);
  std::vector<std::shared_ptr<Job>> out;
  for (auto it = order_.rbegin(); it != order_.rend(); ++it) {
    auto jt = jobs_.find(*it);
    if (jt != jobs_.end()) out.push_back(jt->second);
  }
  return out;
}

void JobManager::patch(const std::string& id, const nlohmann::json& fields) {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = jobs_.find(id);
  if (it == jobs_.end()) return;
  if (fields.is_object()) {
    for (auto fi = fields.begin(); fi != fields.end(); ++fi) it->second->data[fi.key()] = fi.value();
  }
  it->second->updatedAtMs = util::nowMs();
}

void JobManager::addError(const std::string& id, const std::string& message) {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = jobs_.find(id);
  if (it == jobs_.end()) return;
  auto& errs = it->second->data["errors"];
  if (!errs.is_array()) errs = nlohmann::json::array();
  if (errs.size() < 25) errs.push_back(message);
  it->second->updatedAtMs = util::nowMs();
}

void JobManager::finish(const std::string& id, const std::string& state, const nlohmann::json& result,
                        const std::string& message) {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = jobs_.find(id);
  if (it == jobs_.end()) return;
  it->second->state = state;
  it->second->result = result;
  it->second->updatedAtMs = util::nowMs();
  if (!message.empty()) it->second->data["message"] = message;
  if (state == "completed") {
    it->second->data["phase"] = "done";
    it->second->data["progress"] = 100;
  } else if (state == "failed") {
    it->second->data["phase"] = "failed";
  } else if (state == "cancelled") {
    it->second->data["phase"] = "cancelled";
  }
}

bool JobManager::cancel(const std::string& id) {
  std::lock_guard<std::mutex> lock(mu_);
  auto it = jobs_.find(id);
  if (it == jobs_.end() || it->second->state != "running") return false;
  it->second->cancelFlag->store(true);
  it->second->data["phase"] = "cancelling";
  it->second->data["message"] = "Cancellation requested...";
  it->second->updatedAtMs = util::nowMs();
  return true;
}

nlohmann::json JobManager::toJson(const Job& job) {
  std::lock_guard<std::mutex> lock(mu_);
  nlohmann::json j = job.data.is_object() ? job.data : nlohmann::json::object();
  j["id"] = job.id;
  j["type"] = job.type;
  j["state"] = job.state;
  j["createdAtMs"] = job.createdAtMs;
  j["updatedAtMs"] = job.updatedAtMs;
  j["cancelRequested"] = job.cancelFlag->load();
  j["result"] = job.result;
  return j;
}

void JobManager::clearFinished() {
  std::lock_guard<std::mutex> lock(mu_);
  for (auto it = jobs_.begin(); it != jobs_.end();) {
    if (it->second->state != "running") it = jobs_.erase(it);
    else ++it;
  }
  order_.clear();
  for (auto& [id, job] : jobs_) order_.push_back(id);
}

}  // namespace server
