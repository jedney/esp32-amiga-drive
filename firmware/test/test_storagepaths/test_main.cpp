// Host unit tests for lib/StoragePaths: the two volumes' path scheme, user path checks, unique
// names, track rounding of saves, the card type and the removal debouncer.
// Run:  pio test -e native
#include <unity.h>

#include <set>
#include <string>

#include "StoragePaths.h"

using namespace storepath;

void setUp() {}
void tearDown() {}

void test_volumes() {
  TEST_ASSERT_TRUE(volumeOf("/images/a.adf") == Volume::Internal);
  TEST_ASSERT_TRUE(volumeOf("sd:/amiga/images/a.adf") == Volume::Sd);
  TEST_ASSERT_TRUE(volumeOf("builtin:test_a.adf") == Volume::Program);
  TEST_ASSERT_TRUE(volumeOf("embedded:dpaint") == Volume::Program);
  TEST_ASSERT_TRUE(volumeOf("sd:amiga") == Volume::None);
  TEST_ASSERT_TRUE(volumeOf("images/a.adf") == Volume::None);
  TEST_ASSERT_TRUE(volumeOf("") == Volume::None);
  TEST_ASSERT_TRUE(isFile("/a") && isFile("sd:/a") && !isFile("builtin:a"));
  Volume v = Volume::None;
  TEST_ASSERT_TRUE(parseVolume("sd", &v) && v == Volume::Sd);
  TEST_ASSERT_TRUE(parseVolume("internal", &v) && v == Volume::Internal);
  TEST_ASSERT_FALSE(parseVolume("program", &v));
  TEST_ASSERT_EQUAL_STRING("sd", volumeName(Volume::Sd));
}

void test_vfs_paths() {
  TEST_ASSERT_EQUAL_STRING("/littlefs/images/a.adf", vfsPath("/images/a.adf", "/littlefs", "/sd").c_str());
  TEST_ASSERT_EQUAL_STRING("/sd/amiga/images/a b.adf", vfsPath("sd:/amiga/images/a b.adf", "/littlefs", "/sd").c_str());
  TEST_ASSERT_EQUAL_STRING("", vfsPath("builtin:test_a.adf", "/littlefs", "/sd").c_str());
  TEST_ASSERT_EQUAL_STRING("/amiga/x", std::string(relPath("sd:/amiga/x")).c_str());
  TEST_ASSERT_EQUAL_STRING("/images/x", std::string(relPath("/images/x")).c_str());
  TEST_ASSERT_EQUAL_STRING("sd:/amiga/x", onVolume(Volume::Sd, "/amiga/x").c_str());
  TEST_ASSERT_EQUAL_STRING("/images/x", onVolume(Volume::Internal, "/images/x").c_str());
}

void test_user_paths() {
  TEST_ASSERT_EQUAL_STRING("", checkUserPath("/images/a.adf", false).c_str());
  TEST_ASSERT_EQUAL_STRING("", checkUserPath("/amiga/images/Lemmings (Disk 1).adf", false).c_str());
  TEST_ASSERT_EQUAL_STRING("", checkUserPath("/", true).c_str());
  TEST_ASSERT_TRUE(checkUserPath("/", false).size() > 0);
  for (const char *bad : {"", "images", "/images/", "/a/../db", "/..", "/./a", "//a", "/a//b", "/a\\b", "/a\x01"})
    TEST_ASSERT_TRUE_MESSAGE(checkUserPath(bad, true).size() > 0, bad);
  TEST_ASSERT_TRUE(checkUserPath("/" + std::string(250, 'a'), false).size() > 0);
  // Names that merely contain dots are fine.
  TEST_ASSERT_EQUAL_STRING("", checkUserPath("/a/..b/.c", false).c_str());
}

void test_names() {
  TEST_ASSERT_EQUAL_STRING("/a/b", join("/a", "b").c_str());
  TEST_ASSERT_EQUAL_STRING("/b", join("/", "b").c_str());
  TEST_ASSERT_EQUAL_STRING("x.adf", std::string(fileName("sd:/amiga/images/x.adf")).c_str());
  TEST_ASSERT_EQUAL_STRING("test_a.adf", std::string(fileName("builtin:test_a.adf")).c_str());
  TEST_ASSERT_EQUAL_STRING("/amiga/images", std::string(dirName("/amiga/images/x.adf")).c_str());
  TEST_ASSERT_EQUAL_STRING("/", std::string(dirName("/x.adf")).c_str());
  TEST_ASSERT_EQUAL_STRING("sd:/", std::string(dirName("sd:/x.adf")).c_str());
  TEST_ASSERT_EQUAL_STRING("/images/x-recovered.adf", withSuffix("/images/x.adf", "-recovered").c_str());
  TEST_ASSERT_EQUAL_STRING("/images/x-recovered", withSuffix("/images/x", "-recovered").c_str());
  TEST_ASSERT_EQUAL_STRING("/im.ages/x-r", withSuffix("/im.ages/x", "-r").c_str());
  TEST_ASSERT_EQUAL_STRING("/a/.hidden-r", withSuffix("/a/.hidden", "-r").c_str());
}

void test_unique_path() {
  std::set<std::string> taken = {"sd:/i/x.adf", "sd:/i/x (2).adf"};
  auto t = [&](const std::string &p) { return taken.count(p) != 0; };
  TEST_ASSERT_EQUAL_STRING("sd:/i/y.adf", uniquePath("sd:/i/y.adf", t).c_str());
  TEST_ASSERT_EQUAL_STRING("sd:/i/x (3).adf", uniquePath("sd:/i/x.adf", t).c_str());
  taken.insert("/n");
  TEST_ASSERT_EQUAL_STRING("/n (2)", uniquePath("/n", t).c_str());
  TEST_ASSERT_EQUAL_STRING("", uniquePath("/z", [](const std::string &) { return true; }).c_str());
}

// A save writes whole tracks: 11 x 512 bytes on DD, 22 x 512 on HD.
void test_track_span() {
  const uint32_t DD = 11 * 512, SIZE = 901120;
  uint32_t lo = 512, hi = 1024;
  trackSpan(lo, hi, DD, SIZE);
  TEST_ASSERT_EQUAL_UINT32(0, lo);
  TEST_ASSERT_EQUAL_UINT32(DD, hi);
  lo = DD * 40 + 3 * 512;
  hi = DD * 41 + 512;
  trackSpan(lo, hi, DD, SIZE);
  TEST_ASSERT_EQUAL_UINT32(DD * 40, lo);
  TEST_ASSERT_EQUAL_UINT32(DD * 42, hi);
  lo = DD * 159;
  hi = SIZE;  // already the last track's end
  trackSpan(lo, hi, DD, SIZE);
  TEST_ASSERT_EQUAL_UINT32(DD * 159, lo);
  TEST_ASSERT_EQUAL_UINT32(SIZE, hi);
  lo = hi = 0;  // nothing to save
  trackSpan(lo, hi, DD, SIZE);
  TEST_ASSERT_EQUAL_UINT32(0, lo);
  TEST_ASSERT_EQUAL_UINT32(0, hi);
  lo = 22 * 512 + 1;
  hi = 22 * 512 + 2;
  trackSpan(lo, hi, 22 * 512, 2 * SIZE);  // HD
  TEST_ASSERT_EQUAL_UINT32(22 * 512, lo);
  TEST_ASSERT_EQUAL_UINT32(44 * 512, hi);
}

void test_card_type() {
  TEST_ASSERT_EQUAL_STRING("SDSC", cardType(false, 2000000000ull));
  TEST_ASSERT_EQUAL_STRING("SDHC", cardType(true, 15931539456ull));
  TEST_ASSERT_EQUAL_STRING("SDHC", cardType(true, 31914983424ull));
  TEST_ASSERT_EQUAL_STRING("SDXC", cardType(true, 63864569856ull));
}

// Two failed status polls in a row mean the card is gone; one success resets the count.
void test_presence() {
  Presence p;
  TEST_ASSERT_FALSE(p.poll(true));
  TEST_ASSERT_FALSE(p.poll(false));
  TEST_ASSERT_FALSE(p.poll(true));  // a single glitch is forgiven
  TEST_ASSERT_FALSE(p.poll(false));
  TEST_ASSERT_TRUE(p.poll(false));
  TEST_ASSERT_FALSE(p.poll(false));  // reported once
  p.reset();
  TEST_ASSERT_EQUAL_INT(0, p.failures());
  TEST_ASSERT_FALSE(p.poll(false));
  TEST_ASSERT_TRUE(p.poll(false));
}

void test_safe_image_name() {
  using storepath::safeImageName;
  TEST_ASSERT_EQUAL_STRING("Lemmings (Disk 1 of 2).adf", safeImageName("Lemmings (Disk 1 of 2).adf").c_str());
  TEST_ASSERT_EQUAL_STRING("Lemmings.adf", safeImageName("Lemmings.ADF").c_str());
  TEST_ASSERT_EQUAL_STRING("Lemmings.adf", safeImageName("Lemmings.adz").c_str());
  TEST_ASSERT_EQUAL_STRING("Lemmings.adf", safeImageName("Lemmings.adf.gz").c_str());
  TEST_ASSERT_EQUAL_STRING("Lemmings.dms.adf", safeImageName("Lemmings.dms").c_str());
  TEST_ASSERT_EQUAL_STRING("abcdefghi.adf", safeImageName("a/b\\c:d*e?f\"g<h>|i").c_str());
  TEST_ASSERT_EQUAL_STRING("a b.adf", safeImageName("  a \t  b  ").c_str());
  TEST_ASSERT_EQUAL_STRING("a b.adf", safeImageName("a,\x01 b").c_str());
  TEST_ASSERT_EQUAL_STRING("hidden.adf", safeImageName("..hidden...adf").c_str());
  TEST_ASSERT_EQUAL_STRING("Svar På Tal.adf", safeImageName("Svar P\xC3\xA5 Tal.adf").c_str());
  TEST_ASSERT_EQUAL_STRING("ab.adf", safeImageName("a\xFF\xC3" "b").c_str());  // invalid UTF-8 dropped
  TEST_ASSERT_EQUAL_STRING("", safeImageName("").c_str());
  TEST_ASSERT_EQUAL_STRING("", safeImageName("///.adf").c_str());
  // At most 120 bytes with the extension, never cutting a character in two.
  std::string longName;
  for (int i = 0; i < 60; i++) longName += "\xC3\xA5";  // 120 bytes of 'å'
  const std::string s = safeImageName(longName);
  TEST_ASSERT_TRUE(s.size() <= 120);
  TEST_ASSERT_EQUAL_STRING(".adf", s.substr(s.size() - 4).c_str());
  TEST_ASSERT_EQUAL_INT(0, (int)((s.size() - 4) % 2));
  TEST_ASSERT_EQUAL_INT(120, (int)safeImageName(std::string(200, 'x')).size());
}

void test_safe_folder_name() {
  using storepath::safeFolderName;
  TEST_ASSERT_EQUAL_STRING("Lemmings", safeFolderName("Lemmings").c_str());
  TEST_ASSERT_EQUAL_STRING("Monkey Island 2 LeChuck's Revenge", safeFolderName("Monkey Island 2: LeChuck's Revenge").c_str());
  TEST_ASSERT_EQUAL_STRING("a b", safeFolderName("  a/ b.. ").c_str());
  TEST_ASSERT_EQUAL_STRING("Svar På Tal", safeFolderName("Svar P\xC3\xA5 Tal").c_str());
  TEST_ASSERT_EQUAL_STRING("dp5.2", safeFolderName("dp5.2").c_str());
  TEST_ASSERT_EQUAL_STRING("CON_", safeFolderName("CON").c_str());
  TEST_ASSERT_EQUAL_STRING("nul_", safeFolderName("nul").c_str());
  TEST_ASSERT_EQUAL_STRING("com1.txt_", safeFolderName("com1.txt").c_str());
  TEST_ASSERT_EQUAL_STRING("COM10", safeFolderName("COM10").c_str());
  TEST_ASSERT_EQUAL_STRING("Console", safeFolderName("Console").c_str());
  TEST_ASSERT_EQUAL_STRING("", safeFolderName(" ... ").c_str());
  TEST_ASSERT_EQUAL_INT(100, (int)safeFolderName(std::string(150, 'x')).size());
}

void test_label_paths() {
  TEST_ASSERT_EQUAL_STRING(".jpg", pictureExt("a.JPEG").c_str());
  TEST_ASSERT_EQUAL_STRING(".png", pictureExt("x.Png").c_str());
  TEST_ASSERT_EQUAL_STRING(".webp", pictureExt("x.webp").c_str());
  TEST_ASSERT_EQUAL_STRING("", pictureExt("x.gif").c_str());
  TEST_ASSERT_EQUAL_STRING("", pictureExt("noext").c_str());
  TEST_ASSERT_EQUAL_STRING("sd:/amiga/labels/Lemmings/Lemmings-label.jpg",
                           labelFile("sd:/amiga/labels", "Lemmings", "").c_str());
  TEST_ASSERT_EQUAL_STRING("/labels/A b/A b-label.png", labelFile("/labels", "A b", ".png").c_str());
  TEST_ASSERT_EQUAL_STRING("/labels/A/A-thumb.jpg", labelSibling("/labels/A/A-label.png", "thumb").c_str());
  TEST_ASSERT_EQUAL_STRING("/labels/A/A-label.new.jpg", labelSibling("/labels/A/A-label.jpg", "new").c_str());
  TEST_ASSERT_EQUAL_STRING("sd:/l/x/scan-thumb.jpg", labelSibling("sd:/l/x/scan.jpg", "thumb").c_str());
  TEST_ASSERT_TRUE(labelCandidateName("Cover.JPG"));
  TEST_ASSERT_TRUE(labelCandidateName("art.webp"));
  TEST_ASSERT_FALSE(labelCandidateName("A-thumb.jpg"));
  TEST_ASSERT_FALSE(labelCandidateName("A-label.new.jpg"));
  TEST_ASSERT_FALSE(labelCandidateName("._Cover.jpg"));
  TEST_ASSERT_FALSE(labelCandidateName("notes.txt"));
  TEST_ASSERT_FALSE(labelCandidateName("x.jpg.part"));
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_label_paths);
  RUN_TEST(test_safe_folder_name);
  RUN_TEST(test_safe_image_name);
  RUN_TEST(test_volumes);
  RUN_TEST(test_vfs_paths);
  RUN_TEST(test_user_paths);
  RUN_TEST(test_names);
  RUN_TEST(test_unique_path);
  RUN_TEST(test_track_span);
  RUN_TEST(test_card_type);
  RUN_TEST(test_presence);
  return UNITY_END();
}
