#pragma once

#include <chrono>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "qi/common/expected.h"
#include "qi/names/handle_name.h"
#include "qi/native/handles.h"
#include "qi/native/probes.h"
#include "qi/workers/terminable.h"

namespace qi::names {

// The seams the resolver reads names through, one implementation per case, chosen once from the
// probe report (ChooseNameSources): an Unavailable one answers every call with
// NameReason::kUnavailable and the probe's reason. Tests substitute fakes.

// The object types.
class TypeSource {
 public:
  TypeSource() = default;
  TypeSource(const TypeSource&) = delete;
  TypeSource& operator=(const TypeSource&) = delete;
  TypeSource(TypeSource&&) = delete;
  TypeSource& operator=(TypeSource&&) = delete;
  virtual ~TypeSource() = default;

  [[nodiscard]] virtual Result<std::vector<native::ObjectType>> Read() = 0;
};

// NtQueryObject(ObjectTypesInformation).
class NtTypeSource final : public TypeSource {
 public:
  [[nodiscard]] Result<std::vector<native::ObjectType>> Read() override {
    return native::QueryObjectTypes();
  }
};

// Fails with ERROR_NOT_SUPPORTED and the probe's reason.
class UnavailableTypeSource final : public TypeSource {
 public:
  explicit UnavailableTypeSource(std::wstring reason) : reason_(std::move(reason)) {}
  [[nodiscard]] Result<std::vector<native::ObjectType>> Read() override;

 private:
  std::wstring reason_;
};

// The name of a handle duplicated into this process, through a call that can block. One query at a
// time.
class NameQuery {
 public:
  NameQuery() = default;
  NameQuery(const NameQuery&) = delete;
  NameQuery& operator=(const NameQuery&) = delete;
  NameQuery(NameQuery&&) = delete;
  NameQuery& operator=(NameQuery&&) = delete;
  virtual ~NameQuery() = default;

  [[nodiscard]] virtual HandleName Query(void* handle) = 0;
};

// The object name call the terminable region runs. Run allocates nothing and takes no lock.
class ObjectNameCall {
 public:
  ObjectNameCall() = default;
  ObjectNameCall(const ObjectNameCall&) = delete;
  ObjectNameCall& operator=(const ObjectNameCall&) = delete;
  ObjectNameCall(ObjectNameCall&&) = delete;
  ObjectNameCall& operator=(ObjectNameCall&&) = delete;
  virtual ~ObjectNameCall() = default;

  virtual void Run(void* handle) noexcept = 0;
  // What the last Run read, as native::ObjectNameQuery::Name.
  [[nodiscard]] virtual Result<std::wstring> Name() const = 0;
  // As native::ObjectNameQuery::RefusedByDriver.
  [[nodiscard]] virtual bool RefusedByDriver() const noexcept = 0;
};

// NtQueryObject(ObjectNameInformation).
class NtObjectNameCall final : public ObjectNameCall {
 public:
  void Run(void* handle) noexcept override { query_.Run(handle); }
  [[nodiscard]] Result<std::wstring> Name() const override { return query_.Name(); }
  [[nodiscard]] bool RefusedByDriver() const noexcept override { return query_.RefusedByDriver(); }

 private:
  native::ObjectNameQuery query_;
};

// The device a file handle is open on, for a file whose driver refuses the name query. Run
// executes inside the name query's terminable region, so it allocates nothing and takes no lock.
class DeviceNameFallback {
 public:
  DeviceNameFallback() = default;
  DeviceNameFallback(const DeviceNameFallback&) = delete;
  DeviceNameFallback& operator=(const DeviceNameFallback&) = delete;
  DeviceNameFallback(DeviceNameFallback&&) = delete;
  DeviceNameFallback& operator=(DeviceNameFallback&&) = delete;
  virtual ~DeviceNameFallback() = default;

  virtual void Run(void* file) noexcept = 0;
  // The device name the last Run read, or why there is none.
  [[nodiscard]] virtual Result<std::wstring> Name() const = 0;
};

// NtQueryInformationFile(FileVolumeNameInformation).
class NtDeviceNameFallback final : public DeviceNameFallback {
 public:
  void Run(void* file) noexcept override { query_.Run(file); }
  [[nodiscard]] Result<std::wstring> Name() const override { return query_.Name(); }

 private:
  native::DeviceNameQuery query_;
};

// Runs nothing; Name fails with ERROR_NOT_SUPPORTED and the probe's reason.
class UnavailableDeviceNameFallback final : public DeviceNameFallback {
 public:
  explicit UnavailableDeviceNameFallback(std::wstring reason) : reason_(std::move(reason)) {}
  void Run(void* /*file*/) noexcept override {}
  [[nodiscard]] Result<std::wstring> Name() const override;

 private:
  std::wstring reason_;
};

// `names` (NtObjectNameCall) on the terminable worker: a call still blocked at the deadline
// (`deadline` when given and shorter, else the worker's) after entering the query ends the thread
// and answers kPendingIo. A refusal
// RefusedByDriver accepts runs `devices` in the same region and under the same deadline, and its
// device name stands for the name; when it fails too, the name query's error stands. The worker
// keeps the calls of an ended thread that has not left the kernel, and a new pair takes their
// place. The worker outlives it.
class TerminableNameQuery final : public NameQuery {
 public:
  struct Calls {
    std::unique_ptr<ObjectNameCall> names;
    std::unique_ptr<DeviceNameFallback> devices;
  };
  using MakeCalls = std::move_only_function<Calls()>;

  TerminableNameQuery(workers::TerminableWorker& worker, MakeCalls make,
                      std::optional<std::chrono::milliseconds> deadline = std::nullopt)
      : worker_(&worker),
        make_(std::move(make)),
        calls_(std::make_shared<Calls>(make_())),
        deadline_(deadline) {}
  [[nodiscard]] HandleName Query(void* handle) override;

 private:
  workers::TerminableWorker* worker_;
  MakeCalls make_;
  std::shared_ptr<Calls> calls_;
  std::optional<std::chrono::milliseconds> deadline_;
};

class UnavailableNameQuery final : public NameQuery {
 public:
  explicit UnavailableNameQuery(std::wstring reason) : reason_(std::move(reason)) {}
  [[nodiscard]] HandleName Query(void* handle) override;

 private:
  std::wstring reason_;
};

// The full name of a key handle.
class KeyNameQuery {
 public:
  KeyNameQuery() = default;
  KeyNameQuery(const KeyNameQuery&) = delete;
  KeyNameQuery& operator=(const KeyNameQuery&) = delete;
  KeyNameQuery(KeyNameQuery&&) = delete;
  KeyNameQuery& operator=(KeyNameQuery&&) = delete;
  virtual ~KeyNameQuery() = default;

  [[nodiscard]] virtual HandleName Query(void* key) = 0;
};

// NtQueryKey(KeyNameInformation), on the calling thread: a key name does not block.
class NtKeyNameQuery final : public KeyNameQuery {
 public:
  [[nodiscard]] HandleName Query(void* key) override;
};

class UnavailableKeyNameQuery final : public KeyNameQuery {
 public:
  explicit UnavailableKeyNameQuery(std::wstring reason) : reason_(std::move(reason)) {}
  [[nodiscard]] HandleName Query(void* key) override;

 private:
  std::wstring reason_;
};

struct NameSources {
  std::unique_ptr<TypeSource> types;
  std::unique_ptr<NameQuery> names;
  std::unique_ptr<KeyNameQuery> keys;
};

// The Nt sources whose interface the probe report lists available, Unavailable ones otherwise.
// The name query and its device-name fallback run on `worker`, which outlives the sources, each
// within `deadline` as TerminableNameQuery takes it.
[[nodiscard]] NameSources ChooseNameSources(
    const native::ProbeReport& report, workers::TerminableWorker& worker,
    std::optional<std::chrono::milliseconds> deadline = std::nullopt);

// kFailed with `error`'s text.
[[nodiscard]] HandleName FailedName(const Error& error);

}  // namespace qi::names
