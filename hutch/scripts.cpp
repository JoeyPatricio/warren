#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fstream>
#include <iostream>
#include <map>
#include <numeric>
#include <optional>
#include <string>
#include <vector>

using Scripts = std::map<std::string, std::vector<std::string>>;

// Each line is a name and then the command's arguments, separated by tabs.
// Runs of tabs count as one so the columns can be lined up. Blank lines and
// lines starting with '#' are skipped.
std::optional<Scripts> load_scripts(const char *path) {
  std::ifstream file(path);
  if (!file) {
    std::cerr << "Could not open " << path << ": " << std::strerror(errno)
              << "\n";
    return std::nullopt;
  }
  Scripts scripts;
  int number = 0;
  for (std::string line; std::getline(file, line);) {
    ++number;
    if (line.empty() || line[0] == '#') {
      continue;
    }
    std::vector<std::string> fields;
    size_t start = 0;
    while (start < line.size()) {
      size_t end = std::min(line.find('\t', start), line.size());
      if (end > start) {
        fields.push_back(line.substr(start, end - start));
      }
      start = end + 1;
    }
    if (fields.size() < 2) {
      std::cerr << path << ":" << number << ": script has no command\n";
      return std::nullopt;
    }
    std::string name = fields[0];
    fields.erase(fields.begin());
    if (!scripts.emplace(name, std::move(fields)).second) {
      std::cerr << path << ":" << number << ": duplicate script " << name
                << "\n";
      return std::nullopt;
    }
  }
  return scripts;
}

size_t edit_distance(const std::string &a, const std::string &b) {
  std::vector<size_t> row(b.size() + 1);
  std::iota(row.begin(), row.end(), 0);
  for (size_t i = 1; i <= a.size(); ++i) {
    size_t diagonal = row[0];
    row[0] = i;
    for (size_t j = 1; j <= b.size(); ++j) {
      size_t above = row[j];
      row[j] = std::min({row[j] + 1, row[j - 1] + 1,
                         diagonal + (a[i - 1] == b[j - 1] ? 0 : 1)});
      diagonal = above;
    }
  }
  return row[b.size()];
}

// Names a saved script within two edits of `name`, so a typo gets a
// suggestion.
std::string unknown_script(const Scripts &scripts, const std::string &name) {
  std::string reply = "unknown script " + name;
  const std::string *closest = nullptr;
  size_t best = 3;
  for (const auto &script : scripts) {
    size_t distance = edit_distance(name, script.first);
    if (distance < best) {
      best = distance;
      closest = &script.first;
    }
  }
  if (closest != nullptr) {
    reply += ", did you mean " + *closest + "?";
  }
  return reply;
}
