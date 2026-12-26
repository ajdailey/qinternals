#pragma once

// NT declarations for the ntdll interfaces QInternals resolves at run time. The undocumented
// classes and structures are written from the System Informer NT headers (phnt, MIT License,
// LICENSE-phnt.txt in this directory); only the declarations in use are here. Layouts that differ
// by Windows build are in ../layouts, not here.

#include <windows.h>
// winternl.h needs windows.h first.
#include <winternl.h>

#include <bit>
#include <cstddef>

namespace qi::native::nt {

// NTSTATUS values the callers compare (ntstatus.h redefines windows.h names).
inline constexpr NTSTATUS kStatusInfoLengthMismatch = std::bit_cast<NTSTATUS>(0xC0000004U);
inline constexpr NTSTATUS kStatusBufferOverflow = std::bit_cast<NTSTATUS>(0x80000005U);
inline constexpr NTSTATUS kStatusBufferTooSmall = std::bit_cast<NTSTATUS>(0xC0000023U);
inline constexpr NTSTATUS kStatusInvalidDeviceRequest = std::bit_cast<NTSTATUS>(0xC0000010U);
inline constexpr NTSTATUS kStatusObjectNameInvalid = std::bit_cast<NTSTATUS>(0xC0000033U);
inline constexpr NTSTATUS kStatusObjectPathInvalid = std::bit_cast<NTSTATUS>(0xC0000039U);
inline constexpr NTSTATUS kStatusNotSupported = std::bit_cast<NTSTATUS>(0xC00000BBU);

// Information classes. ProcessBasicInformation and ProcessWow64Information
// (NtQueryInformationProcess), ObjectTypeInformation (NtQueryObject) and the four system classes
// winternl.h names (2, 5, 8, 0x17, whose structures it declares with reserved fields) are
// documented; the others are not.
inline constexpr ULONG kSystemPerformanceInformation = 2;           // SYSTEM_INFORMATION_CLASS
inline constexpr ULONG kSystemProcessInformation = 5;               // SYSTEM_INFORMATION_CLASS
inline constexpr ULONG kSystemProcessorPerformanceInformation = 8;  // SYSTEM_INFORMATION_CLASS
inline constexpr ULONG kSystemInterruptInformation = 0x17;          // SYSTEM_INFORMATION_CLASS
inline constexpr ULONG kSystemExtendedHandleInformation = 64;       // SYSTEM_INFORMATION_CLASS
inline constexpr ULONG kObjectNameInformation = 1;                  // OBJECT_INFORMATION_CLASS
inline constexpr ULONG kObjectTypeInformation = 2;                  // OBJECT_INFORMATION_CLASS
inline constexpr ULONG kObjectTypesInformation = 3;                 // OBJECT_INFORMATION_CLASS
inline constexpr ULONG kKeyNameInformation = 3;                     // KEY_INFORMATION_CLASS
inline constexpr ULONG kProcessBasicInformation = 0;                // PROCESSINFOCLASS
inline constexpr ULONG kProcessWow64Information = 26;               // PROCESSINFOCLASS
inline constexpr ULONG kProcessCommandLineInformation = 60;         // PROCESSINFOCLASS
inline constexpr ULONG kThreadQuerySetWin32StartAddress = 9;        // THREADINFOCLASS
inline constexpr ULONG kMemoryMappedFilenameInformation = 2;        // MEMORY_INFORMATION_CLASS
inline constexpr ULONG kMemoryImageInformation = 6;                 // MEMORY_INFORMATION_CLASS
inline constexpr ULONG kFileVolumeNameInformation = 58;             // FILE_INFORMATION_CLASS

// SYSTEM_HANDLE_INFORMATION_EX: this header, then number_of_handles entries.
struct SystemHandleInformationEx {
  ULONG_PTR number_of_handles;
  ULONG_PTR reserved;
};

// SYSTEM_HANDLE_TABLE_ENTRY_INFO_EX.
struct SystemHandleTableEntryInfoEx {
  void* object;
  ULONG_PTR unique_process_id;
  ULONG_PTR handle_value;
  ACCESS_MASK granted_access;
  USHORT creator_back_trace_index;
  USHORT object_type_index;
  ULONG handle_attributes;
  ULONG reserved;
};

// OBJECT_TYPES_INFORMATION: number_of_types, then the entries, each an ObjectTypeInformation
// followed by its name and aligned to a pointer.
struct ObjectTypesInformation {
  ULONG number_of_types;
};

// OBJECT_TYPE_INFORMATION.
struct ObjectTypeInformation {
  UNICODE_STRING type_name;
  ULONG total_number_of_objects;
  ULONG total_number_of_handles;
  ULONG total_paged_pool_usage;
  ULONG total_non_paged_pool_usage;
  ULONG total_name_pool_usage;
  ULONG total_handle_table_usage;
  ULONG high_water_number_of_objects;
  ULONG high_water_number_of_handles;
  ULONG high_water_paged_pool_usage;
  ULONG high_water_non_paged_pool_usage;
  ULONG high_water_name_pool_usage;
  ULONG high_water_handle_table_usage;
  ULONG invalid_attributes;
  GENERIC_MAPPING generic_mapping;
  ULONG valid_access_mask;
  BOOLEAN security_required;
  BOOLEAN maintain_handle_count;
  UCHAR type_index;
  CHAR reserved_byte;
  ULONG pool_type;
  ULONG default_paged_pool_charge;
  ULONG default_non_paged_pool_charge;
};

// KEY_NAME_INFORMATION: name_length bytes of UTF-16 follow, not terminated.
struct KeyNameInformation {
  ULONG name_length;
};

// FILE_VOLUME_NAME_INFORMATION: device_name_length bytes of UTF-16 follow, not terminated.
struct FileVolumeNameInformation {
  ULONG device_name_length;
};

// MEMORY_IMAGE_INFORMATION. ImageFlags bit 0 is ImagePartialMap, bit 1 ImageNotExecutable (an
// image mapped as a resource, LOAD_LIBRARY_AS_IMAGE_RESOURCE), bits 2-5 ImageSigningLevel.
struct MemoryImageInformation {
  void* image_base;
  SIZE_T size_of_image;
  ULONG image_flags;
};
inline constexpr ULONG kImageNotExecutable = 0x2U;

// PROCESS_EXTENDED_BASIC_INFORMATION: ProcessBasicInformation fills it when the length and `size`
// are its size. Flags bit 2 is IsProcessDeleting, bit 7 IsSecureProcess (an IUM trustlet).
struct ProcessExtendedBasicInformation {
  SIZE_T size;
  PROCESS_BASIC_INFORMATION basic_info;
  ULONG flags;
};
inline constexpr ULONG kIsProcessDeleting = 0x4U;
inline constexpr ULONG kIsSecureProcess = 0x80U;

// The 64-bit sizes of the structures above.
inline constexpr std::size_t kSystemHandleInformationExSize = 16;
inline constexpr std::size_t kSystemHandleTableEntryInfoExSize = 40;
inline constexpr std::size_t kObjectTypeInformationSize = 104;
static_assert(sizeof(SystemHandleInformationEx) == kSystemHandleInformationExSize);
static_assert(sizeof(SystemHandleTableEntryInfoEx) == kSystemHandleTableEntryInfoExSize);
static_assert(sizeof(ObjectTypeInformation) == kObjectTypeInformationSize);
inline constexpr std::size_t kMemoryImageInformationSize = 24;
static_assert(sizeof(MemoryImageInformation) == kMemoryImageInformationSize);
inline constexpr std::size_t kProcessExtendedBasicInformationSize = 64;
static_assert(sizeof(ProcessExtendedBasicInformation) == kProcessExtendedBasicInformationSize);

using NtQuerySystemInformationFn = NTSTATUS(NTAPI*)(ULONG information_class, void* information,
                                                    ULONG length, ULONG* return_length);
using NtQueryObjectFn = NTSTATUS(NTAPI*)(HANDLE handle, ULONG information_class, void* information,
                                         ULONG length, ULONG* return_length);
using NtQueryKeyFn = NTSTATUS(NTAPI*)(HANDLE key, ULONG information_class, void* information,
                                      ULONG length, ULONG* result_length);
using NtQueryInformationProcessFn = NTSTATUS(NTAPI*)(HANDLE process, ULONG information_class,
                                                     void* information, ULONG length,
                                                     ULONG* return_length);
using NtQueryInformationThreadFn = NTSTATUS(NTAPI*)(HANDLE thread, ULONG information_class,
                                                    void* information, ULONG length,
                                                    ULONG* return_length);
using NtQueryVirtualMemoryFn = NTSTATUS(NTAPI*)(HANDLE process, void* base_address,
                                                ULONG information_class, void* information,
                                                SIZE_T length, SIZE_T* return_length);
using NtQueryInformationFileFn = NTSTATUS(NTAPI*)(HANDLE file, IO_STATUS_BLOCK* io_status,
                                                  void* information, ULONG length,
                                                  ULONG information_class);
using RtlGetVersionFn = NTSTATUS(NTAPI*)(RTL_OSVERSIONINFOW* version);
// NtCreateFile (Documented, winternl.h): opens relative to OBJECT_ATTRIBUTES.RootDirectory.
using NtCreateFileFn = NTSTATUS(NTAPI*)(HANDLE* file, ACCESS_MASK access,
                                        OBJECT_ATTRIBUTES* attributes, IO_STATUS_BLOCK* io_status,
                                        LARGE_INTEGER* allocation_size, ULONG file_attributes,
                                        ULONG share_access, ULONG create_disposition,
                                        ULONG create_options, void* ea_buffer, ULONG ea_length);

// NtSetInformationFile (Documented, WDK): FileRenameInformation keeps the target relative to the
// FILE_RENAME_INFORMATION's RootDirectory, where SetFileInformationByHandle makes a relative name a
// full path first.
using NtSetInformationFileFn = NTSTATUS(NTAPI*)(HANDLE file, IO_STATUS_BLOCK* io_status,
                                                void* information, ULONG length,
                                                ULONG information_class);
inline constexpr ULONG kFileRenameInformation = 10;  // FILE_INFORMATION_CLASS

// RtlNtStatusToDosError (Documented, winternl.h): the Win32 error of an NTSTATUS.
using RtlNtStatusToDosErrorFn = ULONG(NTAPI*)(NTSTATUS status);

// NtCreateFile's dispositions and options (wdm.h), and the NTSTATUS values its callers map.
inline constexpr ULONG kFileOpen = 1;
inline constexpr ULONG kFileCreate = 2;
inline constexpr ULONG kFileOpenIf = 3;
inline constexpr ULONG kFileDirectoryFile = 0x00000001;
inline constexpr ULONG kFileSynchronousIoNonalert = 0x00000020;
inline constexpr ULONG kFileNonDirectoryFile = 0x00000040;
inline constexpr ULONG kFileCompleteIfOplocked = 0x00000100;
inline constexpr ULONG kFileOpenForBackupIntent = 0x00004000;
inline constexpr ULONG kFileOpenReparsePoint = 0x00200000;
// OBJECT_ATTRIBUTES' flag that ends a name at a reparse point (ntdef.h).
inline constexpr ULONG kObjDontReparse = 0x00001000;
// IO_STATUS_BLOCK::Information of a sharing violation whose holder was asked to let go (ntifs.h).
inline constexpr ULONG_PTR kFileOpbatchBreakUnderway = 9;
inline constexpr NTSTATUS kStatusOplockBreakInProgress = 0x00000108;  // A success code.
inline constexpr NTSTATUS kStatusObjectNameNotFound = std::bit_cast<NTSTATUS>(0xC0000034U);
inline constexpr NTSTATUS kStatusObjectNameCollision = std::bit_cast<NTSTATUS>(0xC0000035U);
inline constexpr NTSTATUS kStatusObjectPathNotFound = std::bit_cast<NTSTATUS>(0xC000003AU);

// The ntdll exports QInternals calls; an export this Windows build lacks is null.
struct NtdllExports {
  NtQuerySystemInformationFn query_system_information = nullptr;
  NtQueryObjectFn query_object = nullptr;
  NtQueryKeyFn query_key = nullptr;
  NtQueryInformationProcessFn query_information_process = nullptr;
  NtQueryInformationThreadFn query_information_thread = nullptr;
  NtQueryVirtualMemoryFn query_virtual_memory = nullptr;
  NtQueryInformationFileFn query_information_file = nullptr;
  RtlGetVersionFn get_version = nullptr;
  NtCreateFileFn create_file = nullptr;
  NtSetInformationFileFn set_information_file = nullptr;
  RtlNtStatusToDosErrorFn status_to_win32 = nullptr;
};

// The exports, resolved with GetProcAddress on the first call and kept for the process life.
[[nodiscard]] const NtdllExports& Ntdll() noexcept;

}  // namespace qi::native::nt
