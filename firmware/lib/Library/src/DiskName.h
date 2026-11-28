// DiskName.h - what a disk image's file name says about it: the title, which disk of how many,
// and (TOSEC names) the year and publisher. Used to name uploaded disks and to propose
// collections. Plain C++17, no ESP-IDF dependencies. The web page has the same rules in
// web/core/diskname.js; both are checked against test/test_library/disk_names.json.
//
// Recognised (case-insensitive):
//   TOSEC        Title v1.2 (1990)(Publisher)(Disk 1 of 3)(...)[cr X][!]
//   groups       Title (Disk 1 of 3), Title (Disk 2), Title (1 of 3), Title [1/3]
//   suffixes     Title - Disk 1, Title_Disk1, Title disk1, Title Disk 1 of 3, Title_d1, Title-1, Title_1
// Otherwise the base is the name with '_' as spaces and the (...) / [...] tags dropped, n = 0.
#pragma once
#include <string>
#include <string_view>

namespace library {

struct NameParts {
  std::string base;       // the title the name gives, "" only for an empty name
  int n = 0, of = 0;      // disk n (1-24) of `of` (0 = not given)
  int year = 0;           // 1970-2100, 0 = not given
  std::string publisher;  // "" = not given
};

NameParts parseDiskName(std::string_view stem);

}  // namespace library
