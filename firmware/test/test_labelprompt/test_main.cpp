// Host unit tests for lib/LabelPrompt: the label prompt for a collection, from the user's brief
// (main/label_prompt_default.txt) and the content template.
// Run:  pio test -e native
#include <unity.h>

#include <stdio.h>

#include <string>

#include "LabelPrompt.h"

using namespace labelprompt;

void setUp() {}
void tearDown() {}

static std::string brief() {
  FILE *f = fopen("main/label_prompt_default.txt", "rb");
  TEST_ASSERT_NOT_NULL_MESSAGE(f, "main/label_prompt_default.txt is missing");
  std::string s;
  char b[1024];
  for (size_t n; (n = fread(b, 1, sizeof b, f)) > 0;) s.append(b, n);
  fclose(f);
  return s;
}

static bool has(const std::string &s, const char *what) { return s.find(what) != std::string::npos; }

static Fields fields(int of, const char *pub = "Electronic Arts", int year = 1995) {
  Fields f;
  f.title = "Deluxe Paint V";
  f.name = "dpaint";
  f.publisher = pub;
  f.year = year;
  f.of = of;
  return f;
}

// The brief is the user's text, verbatim: spot-check the lines the layout depends on.
void test_brief_intact() {
  const std::string b = brief();
  TEST_ASSERT_TRUE(has(b, "Create the artwork for a printed adhesive label for a 3.5-inch floppy disk.\n"));
  TEST_ASSERT_TRUE(has(b, "The label is 63.5 mm wide \xC3\x97 72 mm tall"));
  TEST_ASSERT_TRUE(has(b, "1. Front panel: 0 to 53.9 mm (0 to 637 px; the top 74.9% of the height)."));
  TEST_ASSERT_TRUE(has(b, "must be drawn upside down, rotated 180 degrees"));
  TEST_ASSERT_TRUE(has(b, "Back flap safe area: 24 to 726 px across, 689 to 826 px down; upside down."));
  const Split s = splitBrief(b);
  TEST_ASSERT_TRUE(s.found);
  TEST_ASSERT_TRUE(has(s.before, "LABEL CONTENT AND STYLE\n"));
  const std::string p = build(b, content(DEFAULT_CONTENT, fields(4), Refs::Attached));
  TEST_ASSERT_FALSE(has(p, "[Describe the label here"));
  TEST_ASSERT_TRUE(has(p, "63.5 mm wide"));
  TEST_ASSERT_TRUE(has(p, "637 px"));
  TEST_ASSERT_TRUE(has(p, "upside down"));
  TEST_ASSERT_TRUE(has(p, "LABEL CONTENT AND STYLE\nTitle: Deluxe Paint V\n"));
  TEST_ASSERT_EQUAL_STRING(s.before.c_str(), p.substr(0, s.before.size()).c_str());  // the brief up to it unchanged
}

void test_several_disks() {
  const std::string c = content(DEFAULT_CONTENT, fields(4), Refs::Attached);
  TEST_ASSERT_FALSE(has(c, "{"));
  TEST_ASSERT_FALSE(has(c, "}"));
  TEST_ASSERT_TRUE(has(c, "Title: Deluxe Paint V\nThe original came on 4 disks.\nPublisher: Electronic Arts\nYear: 1995\n"
                          "Base the artwork"));
  TEST_ASSERT_TRUE(has(c, "as the logo or title, and \"4 disks\" small in a bottom corner of the front panel."));
  TEST_ASSERT_TRUE(has(c, "- Back flap: \"Electronic Arts \xC2\xB7 1995\""));
  TEST_ASSERT_TRUE(has(c, "- Spine: \"Deluxe Paint V\""));
  TEST_ASSERT_TRUE(has(c, "STYLE NOTES: Bright, bold colours"));
  TEST_ASSERT_FALSE(has(c, "Disk 1"));
}

// One disk: nothing about disks anywhere; no publisher or year: no empty lines for them.
void test_one_disk_collapses() {
  Fields f = fields(1, "", 0);
  const std::string c = content(DEFAULT_CONTENT, f, Refs::Attached);
  TEST_ASSERT_FALSE(has(c, "disks"));
  TEST_ASSERT_FALSE(has(c, "Publisher:"));
  TEST_ASSERT_FALSE(has(c, "Year:"));
  TEST_ASSERT_FALSE(has(c, "reference images"));
  TEST_ASSERT_TRUE(has(c, "Title: Deluxe Paint V\nBase the artwork"));          // no blank line between
  TEST_ASSERT_TRUE(has(c, "Do not invent a different logo.\nTEXT TO PRINT"));  // nor where the references go
  TEST_ASSERT_TRUE(has(c, "- Back flap: \"dpaint\""));                         // the collection's name
  f.year = 1991;
  TEST_ASSERT_TRUE(has(content(DEFAULT_CONTENT, f, Refs::Attached), "- Back flap: \"1991\""));
}

void test_spine_cut_and_style() {
  Fields f = fields(2);
  f.title = "A Very Long Title \xC3\xA9 That Goes On And On Forever";  // é counts as one character
  f.style = "Pastel.";
  const std::string c = content(DEFAULT_CONTENT, f, Refs::Attached);
  TEST_ASSERT_TRUE(has(c, "- Spine: \"A Very Long Title \xC3\xA9 That Goes On\""));
  TEST_ASSERT_TRUE(has(c, "STYLE NOTES: Pastel."));
  TEST_ASSERT_EQUAL_STRING("ab", cutUtf8("abc", 2).c_str());
  TEST_ASSERT_EQUAL_STRING("\xC3\xA9", cutUtf8("\xC3\xA9x", 1).c_str());
}

void test_references() {
  Fields f = fields(4);
  f.refUrls = {"https://images.launchbox-app.com/a.png", "https://images.launchbox-app.com/b.jpg"};
  const std::string att = content(DEFAULT_CONTENT, f, Refs::Attached);
  TEST_ASSERT_TRUE(has(att, "Do not invent a different logo.\nThe attached reference images are the original Amiga artwork of "
                            "Deluxe Paint V (logo, cover art, disk label, screenshot). Match their logo, characters, style "
                            "and colours.\nTEXT TO PRINT"));
  TEST_ASSERT_FALSE(has(att, "https://"));
  const std::string lnk = content(DEFAULT_CONTENT, f, Refs::Linked);
  TEST_ASSERT_TRUE(has(lnk, "The reference images linked below are the original Amiga artwork of Deluxe Paint V"));
  TEST_ASSERT_TRUE(has(lnk, "and colours.\nhttps://images.launchbox-app.com/a.png\nhttps://images.launchbox-app.com/b.jpg\n"
                            "TEXT TO PRINT"));
  // Taken out again for a request without references.
  const std::string none = content(DEFAULT_CONTENT, fields(4), Refs::Attached);
  TEST_ASSERT_EQUAL_STRING(none.c_str(), withoutReferences(att, f.title).c_str());
  TEST_ASSERT_EQUAL_STRING(none.c_str(), withoutReferences(lnk, f.title).c_str());
  TEST_ASSERT_EQUAL_STRING(none.c_str(), withoutReferences(none, f.title).c_str());
}

void test_pick_references() {
  std::vector<RefImage> all = {
      {3, "NA", "s-na"}, {3, "EU", "s-eu"}, {1, "", "d-any"}, {1, "WW", "d-ww"},
      {0, "UK", "l-uk"}, {0, "DE", "l-de"}, {2, "NA", "f-na"}, {2, "WW", "f-ww"}, {0, "EU", "l-eu"},
  };
  const auto p = pickReferences(all);
  TEST_ASSERT_EQUAL(4, (int)p.size());
  TEST_ASSERT_EQUAL_STRING("l-eu", p[0].url.c_str());  // Logo, EU first
  TEST_ASSERT_EQUAL_STRING("f-ww", p[1].url.c_str());  // Fanart: WW before NA
  TEST_ASSERT_EQUAL_STRING("d-ww", p[2].url.c_str());  // Disc: WW before none
  TEST_ASSERT_EQUAL_STRING("s-eu", p[3].url.c_str());  // Screenshot
  TEST_ASSERT_EQUAL(1, (int)pickReferences({{3, "DE", "x"}}).size());
  TEST_ASSERT_EQUAL(0, (int)pickReferences({}).size());
}

void test_resolve() {
  Source s;
  s.name = "dp";
  s.disks = {{"Electronic Arts", 1995}, {"Electronic Arts", 1995}};
  Fields f = resolve(s);
  TEST_ASSERT_EQUAL_STRING("dp", f.title.c_str());  // no title, no catalogue: the name
  TEST_ASSERT_EQUAL_STRING("Electronic Arts", f.publisher.c_str());
  TEST_ASSERT_EQUAL(1995, f.year);
  TEST_ASSERT_EQUAL(2, f.of);
  // The catalogue fills the gaps; the user's own fields win.
  s.catalogue = true;
  s.catName = "Deluxe Paint V";
  s.catPublisher = "EA";
  s.catYear = 1994;
  f = resolve(s);
  TEST_ASSERT_EQUAL_STRING("Deluxe Paint V", f.title.c_str());
  TEST_ASSERT_EQUAL_STRING("Electronic Arts", f.publisher.c_str());
  TEST_ASSERT_EQUAL(1995, f.year);
  s.title = "My Paint";
  s.disks[1] = {"Someone Else", 1996};  // the disks disagree: the catalogue's
  f = resolve(s);
  TEST_ASSERT_EQUAL_STRING("My Paint", f.title.c_str());
  TEST_ASSERT_EQUAL_STRING("EA", f.publisher.c_str());
  TEST_ASSERT_EQUAL(1994, f.year);
  s.catalogue = false;
  f = resolve(s);
  TEST_ASSERT_EQUAL_STRING("", f.publisher.c_str());
  TEST_ASSERT_EQUAL(0, f.year);
}

void test_brief_without_placeholder() {
  TEST_ASSERT_EQUAL_STRING("Brief.\n\nContent\n", build("Brief.\n", "Content\n").c_str());
  TEST_ASSERT_EQUAL_STRING("A\nC\nB\n", build("A\n  [Describe the label here: x]\nB\n", "C").c_str());
  // An unknown placeholder in the user's template stays.
  TEST_ASSERT_EQUAL_STRING("{nope} Deluxe Paint V\n", content("{nope} {title}\n", fields(1), Refs::Attached).c_str());
}

int main(int, char **) {
  UNITY_BEGIN();
  RUN_TEST(test_brief_intact);
  RUN_TEST(test_several_disks);
  RUN_TEST(test_one_disk_collapses);
  RUN_TEST(test_spine_cut_and_style);
  RUN_TEST(test_references);
  RUN_TEST(test_pick_references);
  RUN_TEST(test_resolve);
  RUN_TEST(test_brief_without_placeholder);
  return UNITY_END();
}
