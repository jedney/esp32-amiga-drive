// label_gen.h - label pictures made by the OpenAI image API on the drive (docs/DESIGN.md,
// "Labels"): the label settings (group `labels`), the prompt for a collection (lib/LabelPrompt,
// filled from the library and the catalogue), and the generation job: one at a time, in its own
// task on core 1, HTTPS through esp_http_client, the response streamed (the base64 image decoded
// as it arrives, never the whole JSON in memory) into a candidate (main/label_store.*).
//
// The API key (labels.key) is write-only and never logged; neither is the prompt (only its length
// and the collection id). It is sent only to labels.endpoint.
#pragma once
#include <stdint.h>

#include <string>
#include <vector>

#include "LabelPrompt.h"

namespace labelgen {

// Settings, the console command `labels`. Before the web server starts.
void begin();

// The prompt for a collection, ready for the page and the job.
struct Prompt {
  bool found = false;
  std::string name;                // the collection's
  labelprompt::Fields fields;      // resolved (refUrls: the references, if labels.refs is on)
  std::vector<labelprompt::RefImage> refs;  // the catalogue artwork chosen (also when labels.refs is off)
  std::string contentLinked;       // the content section for copy-the-prompt (URLs listed)
  std::string contentAttached;     // the content section for on-drive generation (images attached)
  std::string before, after;       // the brief around the content: prompt = before + content + after
  std::string prompt;              // the whole copy-the-prompt text
  std::string catalogueId;         // the title used, "" for none
};
// Reads the library, then the catalogue (call with neither held).
Prompt prompt(const std::string &collId);

// Starts making a label: content = the edited content section ("" = the built one); skip = the
// reference URLs to leave out. Returns the job id, or 0 with *err (plain language) and *code.
uint32_t start(const std::string &collId, const std::string &content, const std::vector<std::string> &skip,
               std::string *err, std::string *code);
bool cancel();  // false if no job runs

struct Status {
  bool keySet = false;
  std::string model, quality;
  bool internetOk = false;
  std::string why;             // why not (plain language), "" if ok
  bool busy = false;
  uint32_t job = 0;            // the running (or last) job
  std::string collId, state, stage, message;  // state: running, done, failed, cancelled
  uint32_t elapsedS = 0;
};
Status status();

}  // namespace labelgen
