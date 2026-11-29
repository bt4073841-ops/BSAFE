// Copyright (C) BSAFE Software
//
// Shared file helpers for LiveGuard (engine + store). Not a public API.

#pragma once

#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

namespace bsafe::service {

std::wstring LiveGuardNormalizePath(std::wstring path);
bool LiveGuardLooksLikeNamedStream(const std::wstring& path);
bool LiveGuardPathIsUnderDir(const std::wstring& path, const std::wstring& dir);
bool LiveGuardVolumeOnline(const std::wstring& path);
bool LiveGuardPathIsFile(const std::wstring& path);
bool LiveGuardCopyFile(const std::wstring& src, const std::wstring& dst, std::uint64_t& bytes,
                       std::string& err);
bool LiveGuardReplaceFile(const std::wstring& live_path, const std::wstring& source_path,
                          std::string& err);
bool LiveGuardInstallReplacement(const std::wstring& live_path, const std::wstring& tmp_path,
                                 std::string& err);
bool LiveGuardReadBytes(const std::wstring& path, std::vector<char>& out, std::string& err);
bool LiveGuardWriteBytes(const std::wstring& path, const void* data, std::size_t n,
                         std::string& err);
bool LiveGuardReadStats(const std::wstring& path, std::uint64_t& size, std::uint64_t& mtime_ft,
                        std::uint64_t* create_ft = nullptr);
bool LiveGuardSetWriteTime(const std::wstring& path, std::uint64_t mtime_ft);
std::uint64_t LiveGuardNowFileTimeUtc();

}  // namespace bsafe::service
