#include "qi/query/regex.h"

#include <cstddef>
#include <cstdint>
#include <expected>
#include <limits>
#include <memory>
#include <stdexcept>
#include <stop_token>
#include <string_view>
#include <utility>
#include <vector>

#include "regex_compiler.h"

namespace qi::query {
namespace {

constexpr std::size_t kNone = std::numeric_limits<std::size_t>::max();
constexpr std::size_t kBitsPerWord = 64;
constexpr std::size_t kStopInterval = 1024;

}  // namespace

std::expected<Regex, RegexError> Regex::Compile(std::wstring_view pattern,
                                                std::shared_ptr<const CaseTable> fold) {
  if (fold && fold->size() != kCaseTableSize) {
    throw std::invalid_argument("Regex::Compile: the case table needs 65,536 entries");
  }
  return CompilePattern(pattern, std::move(fold));
}

wchar_t Regex::Fold(wchar_t unit) const {
  return fold_ ? fold_->at(static_cast<std::size_t>(unit)) : unit;
}

bool Regex::Reads(const Instruction& instruction, wchar_t folded) const {
  switch (instruction.op) {
    case Op::kChar:
      return instruction.ch == folded;
    case Op::kAny:
      return true;
    case Op::kClass: {
      const auto unit = static_cast<std::size_t>(folded);
      return ((classes_.at(instruction.cls).at(unit / kBitsPerWord) >> (unit % kBitsPerWord)) &
              1U) != 0;
    }
    case Op::kSplit:
    case Op::kJump:
    case Op::kBegin:
    case Op::kEnd:
    case Op::kMatch:
      break;
  }
  return false;
}

struct Regex::Scratch {
  std::vector<std::uint32_t> stack;
  // The position whose list each instruction was last added to.
  std::vector<std::size_t> stamps;
  std::vector<std::uint32_t> current;
  std::vector<std::uint32_t> next;
  std::size_t entered = 0;
};

Regex::Workspace::Workspace() : scratch_(std::make_unique<Scratch>()) {}
Regex::Workspace::Workspace(Workspace&&) noexcept = default;
Regex::Workspace& Regex::Workspace::operator=(Workspace&&) noexcept = default;
Regex::Workspace::~Workspace() = default;

bool Regex::Close(std::vector<std::uint32_t>& list, std::uint32_t pc, Cursor cursor,
                  Scratch& scratch) const {
  scratch.stack.clear();
  scratch.stack.push_back(pc);
  while (!scratch.stack.empty()) {
    const std::uint32_t current = scratch.stack.back();
    scratch.stack.pop_back();
    if (scratch.stamps.at(current) == cursor.pos) {
      continue;
    }
    scratch.stamps.at(current) = cursor.pos;
    ++scratch.entered;
    const Instruction& instruction = program_.at(current);
    const auto target = [current](std::int32_t offset) {
      return static_cast<std::uint32_t>(static_cast<std::int64_t>(current) + offset);
    };
    switch (instruction.op) {
      case Op::kMatch:
        return true;
      case Op::kJump:
        scratch.stack.push_back(target(instruction.x));
        break;
      case Op::kSplit:
        scratch.stack.push_back(target(instruction.y));
        scratch.stack.push_back(target(instruction.x));
        break;
      case Op::kBegin:
        if (cursor.pos == 0) {
          scratch.stack.push_back(current + 1);
        }
        break;
      case Op::kEnd:
        if (cursor.pos == cursor.size) {
          scratch.stack.push_back(current + 1);
        }
        break;
      case Op::kChar:
      case Op::kAny:
      case Op::kClass:
        list.push_back(current);
        break;
    }
  }
  return false;
}

bool Regex::Search(std::wstring_view text, const std::stop_token& stop) const {
  std::size_t entered = 0;
  return Search(text, stop, entered);
}

bool Regex::Search(std::wstring_view text, const std::stop_token& stop,
                   std::size_t& entered) const {
  Workspace workspace;
  const bool found = Search(text, stop, workspace);
  entered += workspace.scratch_->entered;
  return found;
}

bool Regex::Search(std::wstring_view text, const std::stop_token& stop,
                   Workspace& workspace) const {
  if (!workspace.scratch_) {
    workspace.scratch_ = std::make_unique<Scratch>();
  }
  Scratch& scratch = *workspace.scratch_;
  scratch.stamps.assign(program_.size(), kNone);
  scratch.stack.reserve(program_.size() * 2);
  scratch.current.clear();
  scratch.current.reserve(program_.size());
  scratch.next.reserve(program_.size());
  scratch.entered = 0;
  return Run(text, stop, scratch);
}

bool Regex::Run(std::wstring_view text, const std::stop_token& stop, Scratch& scratch) const {
  std::vector<std::uint32_t>& current = scratch.current;
  std::vector<std::uint32_t>& next = scratch.next;
  for (std::size_t pos = 0;; ++pos) {
    // Unanchored: a new thread starts at every position.
    if (Close(current, 0, Cursor{.pos = pos, .size = text.size()}, scratch)) {
      return true;
    }
    if (pos == text.size()) {
      return false;
    }
    if (pos % kStopInterval == kStopInterval - 1 && stop.stop_requested()) {
      return false;
    }
    const wchar_t folded = Fold(text.at(pos));
    next.clear();
    for (const std::uint32_t pc : current) {
      if (Reads(program_.at(pc), folded) &&
          Close(next, pc + 1, Cursor{.pos = pos + 1, .size = text.size()}, scratch)) {
        return true;
      }
    }
    std::swap(current, next);
  }
}

}  // namespace qi::query
