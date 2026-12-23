// Host tests for ProfileEngine.h: unit checks, then the three example profiles run
// against a crude machine model (vibratory pump, puck, scale).
//   g++ -std=c++17 -O1 -Wall -I. tools/profile-test/test.cpp -o /tmp/pt && /tmp/pt [-v]
#include "ProfileEngine.h"
#include "ProfileJson.h"
#include "ManualTrace.h"
#include "ProfileIds.h"
#include "ReplayBody.h"
#include "ReplayState.h"
#include <cassert>
#include <cstdio>
#include <cstring>
#include <initializer_list>
#include <string>

using namespace prof;

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)
static bool near(float a, float b, float tol = 0.01f) { return fabsf(a - b) <= tol; }

// ---- builders ----------------------------------------------------------------
static Phase ph(const char *name, Control c, float to, Curve cv = CURVE_FLAT, Axis ax = AXIS_TIME,
                float from = NAN, float limit = NAN) {
  Phase p{};
  strncpy(p.name, name, NAME_LEN - 1);
  p.control = c; p.curve = cv; p.axis = ax; p.from = from; p.to = to; p.limit = limit;
  return p;
}
static Phase &ex(Phase &p, ExitKind k, float v, bool below = false) {
  p.exits[p.nExits++] = {(uint8_t)k, below, v};
  return p;
}
static Profile profile(const char *name, float target, std::initializer_list<Phase> phases) {
  Profile p{};
  strncpy(p.name, name, NAME_LEN - 1);
  p.targetWeight = target;
  for (auto &x : phases) p.phases[p.nPhases++] = x;
  return p;
}

// The three profiles from the request
static Profile shot1() {
  Phase a = ph("Pre-infusao", CTRL_PRESSURE, 2);   ex(a, EX_WEIGHT, 0.5); ex(a, EX_PHASE_TIME, 25);
  Phase b = ph("Bloom", CTRL_PAUSE, 0);            ex(b, EX_PHASE_TIME, 30);
  Phase c = ph("Subida", CTRL_POWER, 100, CURVE_FLAT, AXIS_TIME, NAN, 9); ex(c, EX_PRESSURE, 6);
  Phase d = ph("5.5 bar", CTRL_PRESSURE, 5.5);     ex(d, EX_PHASE_TIME, 1);
  Phase e = ph("5 bar", CTRL_PRESSURE, 5);         ex(e, EX_PHASE_TIME, 1);
  Phase f = ph("Fluxo", CTRL_FLOW, 2, CURVE_FLAT, AXIS_TIME, NAN, 9); ex(f, EX_WEIGHT, 44);
  Phase g = ph("Fim", CTRL_END, 0);
  return profile("Shot 1", 44, {a, b, c, d, e, f, g});
}
static Profile shot2() {
  Phase a = ph("Sino", CTRL_PRESSURE, 9, CURVE_BELL, AXIS_WEIGHT, 2); ex(a, EX_WEIGHT_PCT, 100);
  Phase b = ph("Fim", CTRL_END, 0);
  return profile("Shot 2", NAN, {a, b});
}
static Profile shot3() {
  Phase a = ph("Fluxo 2", CTRL_FLOW, 2, CURVE_FLAT, AXIS_TIME, NAN, 6); ex(a, EX_WEIGHT_PCT, 60);
  Phase b = ph("Declinio", CTRL_PRESSURE, 3, CURVE_LINEAR, AXIS_WEIGHT, NAN); ex(b, EX_WEIGHT_PCT, 100);
  Phase c = ph("Fim", CTRL_END, 0);
  return profile("Shot 3", NAN, {a, b, c});
}

// ---- unit checks ---------------------------------------------------------------
static void units() {
  CHECK(near(shape(CURVE_FLAT, 1, 5, 0.3f), 5));
  CHECK(near(shape(CURVE_LINEAR, 1, 5, 0.5f), 3));
  CHECK(near(shape(CURVE_EASE, 0, 1, 0.5f), 0.5f));
  CHECK(near(shape(CURVE_BELL, 2, 9, 0.5f), 9));
  CHECK(shape(CURVE_BELL, 2, 9, 0.0f) < 2.2f);
  CHECK(shape(CURVE_BELL, 2, 9, 1.0f) < 2.2f);
  CHECK(near(shape(CURVE_LINEAR, 1, 5, 2.0f), 5));   // clamped

  char buf[96];
  Profile ok = shot1();
  CHECK(validate(ok, buf, sizeof buf)[0] == 0);
  Profile bad = profile("x", NAN, {ph("ramp", CTRL_PRESSURE, 9, CURVE_LINEAR, AXIS_TIME, 0)});
  CHECK(validate(bad, buf, sizeof buf)[0] != 0);
  Profile none = profile("x", NAN, {});
  CHECK(validate(none, buf, sizeof buf)[0] != 0);

  // Time exits and a linear time ramp
  Phase r = ph("ramp", CTRL_PRESSURE, 9, CURVE_LINEAR, AXIS_TIME, 1); ex(r, EX_PHASE_TIME, 10);
  Profile pr = profile("r", 36, {r, ph("end", CTRL_END, 0)});
  Runner run;
  Sensors s{0, 0, NAN, NAN, 93, 0};
  run.start(&pr, 36, s);
  s.shotMs = 5000;
  Command c = run.update(s);
  CHECK(c.phase == 0 && near(c.target, 5));
  s.shotMs = 10000;
  c = run.update(s);   // exit hit -> enters "end"
  CHECK(c.control == CTRL_END && run.ended());

  // Weight exits are ignored without a scale
  Phase w = ph("w", CTRL_PRESSURE, 9); ex(w, EX_WEIGHT, 5);
  Profile pw = profile("w", 36, {w, ph("end", CTRL_END, 0)});
  run.start(&pw, 36, s);
  s.weight = NAN;
  CHECK(run.update(s).phase == 0);
  s.weight = 6;
  CHECK(run.update(s).control == CTRL_END);

  // "from" left empty starts from the measured value
  Phase d = ph("d", CTRL_PRESSURE, 3, CURVE_LINEAR, AXIS_WEIGHT); ex(d, EX_WEIGHT, 20);
  Profile pd = profile("d", 36, {d});
  Sensors s2{0, 8, 10, 2, 93, 50};
  run.start(&pd, 36, s2);
  CHECK(near(run.update(s2).target, 8));
  s2.weight = 15;
  CHECK(near(run.update(s2).target, 5.5f));
  s2.weight = 21;
  run.update(s2);
  CHECK(run.ended());   // last phase done, no explicit end

  // Pump mapping
  CHECK(PumpCtl::powerToDimmer(0) == 0);
  CHECK(PumpCtl::powerToDimmer(100) == 255);
  CHECK(PumpCtl::powerToDimmer(1) == 120);
  CHECK(near(PumpCtl::basePower(9), 160));
  CHECK(near(PumpCtl::basePower(3.5f), 141.5f));
}

// ---- machine model ---------------------------------------------------------------
struct Machine {
  float p = 0, basket = 0, absorbed = 0, cup = 0, cupFlow = 0;
  void step(int dimmer, float dt) {
    float frac = dimmer < 120 ? 0 : (dimmer - 110) / 145.0f;
    float pmax = 15 * frac;
    float q = frac <= 0 ? 0 : 7.0f * frac * fmaxf(0, 1 - p / pmax);   // pump, ml/s
    // the first 8 ml fill the headspace (no pressure), then the puck resists
    float puck = basket < 8 ? 0 : p / 3.5f;
    basket += q * dt;
    p = basket < 8 ? 0 : fmaxf(0, p + 4.0f * (q - puck) * dt);
    // the puck soaks up 8 ml before coffee reaches the cup, then ~0.8 s of lag
    if (absorbed < 8) absorbed += puck * dt;
    else cupFlow += (puck * 0.92f - cupFlow) * dt / 0.8f;
    cup += cupFlow * dt;
  }
};

static void simulate(const Profile &pr, float screenTarget, float weightOffset, bool verbose) {
  Machine m;
  Runner run;
  PumpCtl pump;
  FlowMeter fm;
  pump.reset();
  fm.reset();
  float target = isnan(pr.targetWeight) ? screenTarget : pr.targetWeight;
  int dimmer = 0;
  Sensors s{0, 0, 0, 0, 93, 0};
  run.start(&pr, target, s);
  printf("\n== %s (target %.0f g, stop at %.0f g)\n", pr.name, target, target - weightOffset);
  int lastPhase = -1;
  uint32_t stopMs = 0;
  bool stopped = false;
  for (uint32_t ms = 0; ms <= 120000; ms += PumpCtl::PERIOD_MS) {
    for (int k = 0; k < 5; k++) m.step(dimmer, 0.01f);
    s.shotMs = ms;
    s.pressure = ms < 500 ? 0 : m.p;
    float w = ms < 1500 ? NAN : roundf(m.cup * 10) / 10;   // scale checked after 1.5 s
    s.weight = w;
    s.flow = fm.update(ms, w);
    s.powerPct = PumpCtl::dimmerToPower(dimmer);
    if (!stopped && !isnan(w) && w >= target - weightOffset) { stopped = true; stopMs = ms; }
    Command c = run.update(s);
    if (!stopped && run.ended()) { stopped = true; stopMs = ms; }
    if (stopped) {
      dimmer = 0;
      if (ms - stopMs > 3000) break;
      continue;
    }
    if (c.phase != lastPhase) {
      printf("  %5.1fs  phase %d %-12s  P %.1f bar  w %.1f g\n", ms / 1000.0, c.phase + 1,
             pr.phases[c.phase].name, s.pressure, isnan(w) ? 0 : w);
      lastPhase = c.phase;
    }
    dimmer = pump.update(c, s);
    if (verbose && ms % 1000 == 0)
      printf("         t %5.1f  P %5.2f (tgt %5.2f)  flow %4.2f  w %5.1f  dim %3d\n", ms / 1000.0,
             s.pressure, c.control == CTRL_FLOW ? c.target : pump.pressureTarget(),
             isnan(s.flow) ? 0 : s.flow, isnan(w) ? 0 : w, dimmer);
  }
  printf("  pump stop %.1fs, cup %.1f g after drips\n", stopMs / 1000.0, m.cup);
  CHECK(stopped && stopMs > 5000);
  CHECK(m.cup > target - weightOffset - 1);
}

static void jsonWriter() {
  static char buf[4096];
  Profile p = shot1();
  size_t n = writeJson(p, "a1b2c3d4", buf, sizeof(buf));
  CHECK(n > 0 && n == strlen(buf));
  CHECK(strstr(buf, "\"id\":\"a1b2c3d4\""));
  CHECK(strstr(buf, "\"name\":\"Shot 1\""));
  CHECK(strstr(buf, "\"targetWeight\":44"));
  CHECK(strstr(buf, "\"control\":\"power\""));
  CHECK(strstr(buf, "\"limit\":9"));
  CHECK(strstr(buf, "\"from\":null"));
  CHECK(strstr(buf, "{\"type\":\"pressure\",\"op\":\">=\",\"value\":6}"));
  CHECK(writeJson(p, nullptr, buf, 10) == 0);
  writeJson(shot2(), nullptr, buf, sizeof(buf));
  CHECK(!strstr(buf, "\"id\"") && strstr(buf, "\"targetWeight\":null"));
  Profile q = shot1();
  q.phases[0].to = 2.456f;
  writeJson(q, "x", buf, sizeof(buf));
  CHECK(strstr(buf, "\"to\":2.46"));
  q.phases[2].limit = INFINITY;
  q.phases[0].exits[0].value = -INFINITY;
  CHECK(writeJson(q, "x", buf, sizeof(buf)));
  CHECK(strstr(buf, "\"limit\":null") && strstr(buf, "\"value\":null") && !strstr(buf, ":inf") && !strstr(buf, ":-inf"));
}

static bool validUtf8(const char *s) {
  for (const unsigned char *p = (const unsigned char *)s; *p;) {
    int n = *p < 0x80 ? 1 : (*p & 0xE0) == 0xC0 ? 2 : (*p & 0xF0) == 0xE0 ? 3 : (*p & 0xF8) == 0xF0 ? 4 : 0;
    if (!n) return false;
    for (int i = 1; i < n; i++) if ((p[i] & 0xC0) != 0x80) return false;
    p += n;
  }
  return true;
}

static void names() {
  char out[NAME_LEN];
  std::string a29(29, 'a'), a30(30, 'a'), a28(28, 'a'), a27(27, 'a');
  const char *ellipsis = "\xE2\x80\xA6", *fire = "\xF0\x9F\x94\xA5";

  copyName(out, (a29 + ellipsis + "x").c_str());
  CHECK(validUtf8(out) && std::string(out) == a29);
  copyName(out, (a28 + ellipsis + "x").c_str());
  CHECK(validUtf8(out) && std::string(out) == a28 + ellipsis);
  copyName(out, (a29 + fire).c_str());
  CHECK(validUtf8(out) && std::string(out) == a29);
  copyName(out, (a28 + fire).c_str());
  CHECK(validUtf8(out) && std::string(out) == a28);
  copyName(out, (a27 + fire).c_str());
  CHECK(validUtf8(out) && std::string(out) == a27 + fire);
  copyName(out, (a30 + "\xC3\xA9").c_str());
  CHECK(validUtf8(out) && std::string(out) == a30);
  copyName(out, "Caf\xC3\xA9 \"x\"\n");
  CHECK(!strcmp(out, "Caf\xC3\xA9 x"));
  copyName(out, nullptr);
  CHECK(!strcmp(out, ""));
}

static void replayState() {
  ReplayState r;
  r.shotStarted();
  CHECK(!r.armed && !r.running);
  CHECK(!r.shotEnded(true));
  r.arm();
  r.shotStarted();
  CHECK(!r.armed && r.running);
  CHECK(!r.shotEnded(false));
  CHECK(r.armed && !r.running);
  r.shotStarted();
  CHECK(r.shotEnded(true));
  CHECK(!r.armed && !r.running);
  r.arm();
  r.clear();
  CHECK(!r.armed && !r.running);
}

static void manualTrace() {
  ManualTrace m;
  CHECK(m.add(0, 2) && m.add(10000, 9));
  CHECK(m.size() == 2 && m.endMs() == 10000);
  CHECK(near(m.targetAt(5000), 5.5f));
  CHECK(near(m.targetAt(0), 2));
  CHECK(near(m.targetAt(10000), 9));
  CHECK(isnan(m.targetAt(10001)));
  m.clear();
  CHECK(m.size() == 0 && isnan(m.targetAt(0)));
  CHECK(m.add(6000, 3));
  CHECK(!m.add(5000, 3));
  CHECK(!m.add(6000, 3));
  CHECK(!m.add(7000, 9.5f));
  CHECK(!m.add(7000, -0.1f));
  CHECK(!m.add(7000, NAN));
  CHECK(m.size() == 1);
  m.clear();
  CHECK(m.add(3000, 4) && m.add(4000, 6));
  CHECK(near(m.targetAt(1000), 4));
  CHECK(near(m.targetAt(3500), 5));
  CHECK(near(m.targetAt(3600), 5.2f) && near(m.targetAt(3100), 4.2f));
  m.clear();
  for (uint32_t i = 0; i < ManualTrace::MAX_POINTS; i++) CHECK(m.add(i * 10, 5));
  CHECK(!m.add(ManualTrace::MAX_POINTS * 10, 5));
  CHECK(near(m.targetAt(5555), 5));

  static ManualTrace w, before;
  w.clear();
  for (uint32_t i = 0; i < 50; i++) CHECK(w.add(500 + i * 137 + (i % 3) * 40, (float)((i * 7) % 90) / 10.0f));
  bool same = true;
  for (uint32_t t = 0; t <= w.endMs() + 200; t += 13) {
    float a = w.targetAt(t), b = w.peekTargetAt(t);
    same = same && (isnan(a) ? isnan(b) : near(a, b));
  }
  CHECK(same);
  CHECK(near(w.peekTargetAt(w.endMs()), w.targetAt(w.endMs())));
  CHECK(near(w.peekTargetAt(0), w.targetAt(500)));
  w.targetAt(3000);
  memcpy((void *)&before, (const void *)&w, sizeof w);
  w.peekTargetAt(100);
  w.peekTargetAt(4000);
  w.peekTargetAt(w.endMs());
  CHECK(memcmp((const void *)&before, (const void *)&w, sizeof w) == 0);
  w.clear();
  CHECK(isnan(w.peekTargetAt(0)));
  CHECK(w.add(100, 3));
  CHECK(near(w.peekTargetAt(100), 3) && isnan(w.peekTargetAt(101)));
}

static void replayBody() {
  using namespace replaybody;
  auto find = [](const char *s, const char *k) { return findTopKey(s, s + strlen(s), k); };
  const char *b = "{\"label\":\"manualTrace [x\",\"profileDoc\":{\"manualTrace\":1},\"manualTrace\" : [[0,2]]}";
  const char *v = find(b, "manualTrace");
  CHECK(v && !strncmp(v, "[[0,2]]", 7));
  CHECK(find("{\"a\":{\"manualTrace\":[]}}", "manualTrace") == nullptr);
  CHECK(find("{\"a\":\"\\\"manualTrace\\\":[\"}", "manualTrace") == nullptr);
  const char *n = find("{\"manualTrace\":null}", "manualTrace");
  CHECK(n && isNullValue(n, n + 4));

  ManualTrace m;
  auto trace = [&](const char *s) { m.clear(); return parseTrace(s, s + strlen(s), m); };
  CHECK(trace(" [ [0, 2] , [0.25,2.5],[1.5 ,9] ] ") == nullptr);
  CHECK(m.size() == 3 && m.endMs() == 1500 && near(m.targetAt(250), 2.5f));
  CHECK(trace("[]") != nullptr);
  CHECK(trace("[[0,2],[0,3]]") != nullptr);
  CHECK(trace("[[0,2],[1,9.5]]") != nullptr);
  CHECK(trace("[[0,null]]") != nullptr);
  CHECK(trace("[[0,2]") != nullptr);
  CHECK(trace("[[0,2],]") != nullptr);
  CHECK(trace("[[-1,2]]") != nullptr);
  CHECK(trace("[[0,2,3]]") != nullptr);
  CHECK(trace("[[1e999,2]]") != nullptr);

  const Limit &temp = RECIPE_LIMITS[0], &pressure = RECIPE_LIMITS[1];
  CHECK(recipeValueOk(temp, 93.5f) && !recipeValueOk(temp, 97) && !recipeValueOk(temp, NAN));
  CHECK(recipeValueOk(pressure, 9) && !recipeValueOk(pressure, 9.5f) && !recipeValueOk(pressure, 2));
}

static void profileIds() {
  using namespace profstore;
  CHECK(validId("0a1b2c3d"));
  CHECK(!validId("0A1B2C3D"));
  CHECK(!validId("0a1b2c3"));
  CHECK(!validId("0a1b2c3d4"));
  CHECK(!validId("0a1b2c3g"));
  CHECK(!validId("../x.jso"));
  CHECK(!validId(""));
  CHECK(!validId(nullptr));

  char id[ID_LEN + 1];
  formatId(0x1a2b, id);
  CHECK(!strcmp(id, "00001a2b") && validId(id));
  formatId(0xffffffffu, id);
  CHECK(!strcmp(id, "ffffffff"));

  CHECK(idFromFileName("/profiles/0a1b2c3d.json", id) && !strcmp(id, "0a1b2c3d"));
  CHECK(idFromFileName("0a1b2c3d.json", id) && !strcmp(id, "0a1b2c3d"));
  CHECK(!idFromFileName("/profiles/0a1b2c3d.tmp", id));
  CHECK(!idFromFileName("/profiles/0A1B2C3D.json", id));
  CHECK(!idFromFileName("/profiles/0a1b2c3d.json.bak", id));
  CHECK(!idFromFileName("/profiles/abc.json", id));
  CHECK(!idFromFileName(nullptr, id));
}

int main(int argc, char **argv) {
  bool v = argc > 1 && !strcmp(argv[1], "-v");
  units();
  jsonWriter();
  names();
  replayState();
  manualTrace();
  replayBody();
  profileIds();
  simulate(shot1(), 36, 4, v);
  simulate(shot2(), 36, 4, v);
  simulate(shot3(), 36, 4, v);
  printf(fails ? "\n%d FAILED\n" : "\nall ok\n", fails);
  return fails ? 1 : 0;
}
