// The pe_headers, pe_version and pdb_info seed corpora: each committed seed equals the image,
// resource or PDB pe_builder.h or debug_builder.h builds for it, replays through its fuzz harness,
// and parses to its expected outcome.

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include "debug_builder.h"
#include "pe_builder.h"
#include "qi/pe/debug_info.h"
#include "qi/pe/pe_image.h"

namespace qi::pe::fuzz {
int HeadersOneInput(const std::uint8_t* data, std::size_t size);
int VersionOneInput(const std::uint8_t* data, std::size_t size);
int PdbOneInput(const std::uint8_t* data, std::size_t size);
}  // namespace qi::pe::fuzz

namespace qi::pe {
namespace {

using testing::Bytes;
using testing::Seed;
// The error code of the first failing call; nullopt when every call succeeds.
using Outcome = std::optional<std::uint32_t>;

[[nodiscard]] Bytes ReadFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  const std::vector<char> chars((std::istreambuf_iterator<char>(file)),
                                std::istreambuf_iterator<char>());
  Bytes bytes(chars.size());
  for (std::size_t i = 0; i < chars.size(); ++i) {
    bytes.at(i) = static_cast<std::byte>(chars.at(i));
  }
  return bytes;
}

[[nodiscard]] Outcome ImageOutcome(std::span<const std::byte> image) {
  const Result<ImageHeaders> headers = ParseHeaders(image);
  if (!headers) {
    return headers.error().code();
  }
  if (const auto names = ExportNames(image, *headers); !names) {
    return names.error().code();
  }
  const Result<std::span<const std::byte>> resource = FindVersionResource(image, *headers);
  if (!resource) {
    return resource.error().code();
  }
  if (const auto version = ParseVersionResource(*resource); !version) {
    return version.error().code();
  }
  return std::nullopt;
}

[[nodiscard]] Outcome VersionOutcome(std::span<const std::byte> resource) {
  if (const auto version = ParseVersionResource(resource); !version) {
    return version.error().code();
  }
  return std::nullopt;
}

[[nodiscard]] Outcome PdbOutcome(std::span<const std::byte> file) {
  const ReadRange read = [file](FileRange range) -> Result<std::vector<std::byte>> {
    const std::span<const std::byte> part =
        file.subspan(static_cast<std::size_t>(range.offset), static_cast<std::size_t>(range.size));
    return std::vector<std::byte>(part.begin(), part.end());
  };
  if (const auto identity = ReadPdbIdentity(file.size(), read); !identity) {
    return identity.error().code();
  }
  return std::nullopt;
}

using Harness = int (*)(const std::uint8_t*, std::size_t);
using Classify = Outcome (*)(std::span<const std::byte>);

void Replay(const wchar_t* corpus, const std::vector<Seed>& seeds,
            const std::map<std::string, Outcome>& expected, Harness harness, Classify classify) {
  std::map<std::string, Bytes> built;
  for (const Seed& seed : seeds) {
    built.emplace(seed.file, seed.bytes);
  }
  std::size_t replayed = 0;
  for (const auto& entry : std::filesystem::directory_iterator(corpus)) {
    const std::string name = entry.path().filename().string();
    const Bytes bytes = ReadFile(entry.path());
    std::vector<std::uint8_t> input(bytes.size());
    for (std::size_t i = 0; i < bytes.size(); ++i) {
      input.at(i) = std::to_integer<std::uint8_t>(bytes.at(i));
    }
    EXPECT_EQ(harness(input.data(), input.size()), 0) << name;
    const auto seed = built.find(name);
    ASSERT_NE(seed, built.end()) << "a seed the builder does not make: " << name;
    EXPECT_EQ(bytes, seed->second) << name << " differs from the builder's bytes";
    const auto outcome = expected.find(name);
    ASSERT_NE(outcome, expected.end()) << "a seed without an expected outcome: " << name;
    EXPECT_EQ(classify(bytes), outcome->second) << name;
    ++replayed;
  }
  EXPECT_EQ(replayed, seeds.size());
  EXPECT_EQ(replayed, expected.size());
}

TEST(PeCorpusTest, ReplaysTheHeadersCorpus) {
  const std::map<std::string, Outcome> expected = {
      {"pe32plus.bin", std::nullopt},
      {"pe32.bin", std::nullopt},
      {"no_version.bin", kErrorResourceTypeNotFound},
      {"truncated.bin", kErrorBadExeFormat},
      {"huge_sections.bin", kErrorBadExeFormat},
      {"huge_names.bin", kErrorBadExeFormat},
      {"packed.bin", std::nullopt},
  };
  Replay(QI_PE_HEADERS_CORPUS, testing::HeaderSeeds(), expected, &fuzz::HeadersOneInput,
         &ImageOutcome);
}

TEST(PeCorpusTest, ReplaysTheVersionCorpus) {
  const std::map<std::string, Outcome> expected = {
      {"two_languages.bin", std::nullopt},    {"value_in_bytes.bin", std::nullopt},
      {"past_parent.bin", kErrorInvalidData}, {"wrong_root.bin", kErrorInvalidData},
      {"bad_table_key.bin", std::nullopt},
  };
  Replay(QI_PE_VERSION_CORPUS, testing::VersionSeeds(), expected, &fuzz::VersionOneInput,
         &VersionOutcome);
}

TEST(PeCorpusTest, ReplaysThePdbCorpus) {
  const std::map<std::string, Outcome> expected = {
      {"valid.bin", std::nullopt},
      {"no_dbi.bin", std::nullopt},
      {"wrong_magic.bin", kErrorInvalidData},
      {"bad_block_size.bin", kErrorInvalidData},
      {"block_past_end.bin", kErrorInvalidData},
      {"huge_stream_count.bin", kErrorInvalidData},
      {"truncated.bin", kErrorInvalidData},
      {"short_info.bin", kErrorInvalidData},
  };
  Replay(QI_PDB_INFO_CORPUS, testing::PdbSeeds(), expected, &fuzz::PdbOneInput, &PdbOutcome);
}

}  // namespace
}  // namespace qi::pe
