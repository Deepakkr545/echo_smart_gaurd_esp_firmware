#include "stats.h"
#include "esg_part15_policy.h"
#include "config.h"
#include <time.h>
#include <limits.h>

namespace Stats {

static float minDist = -1, maxDist = -1, avgAccum = 0;
static uint32_t avgCount = 0;
static int lastDay = -1;
static uint32_t todayIntrusions = 0, todayAlerts = 0;

static int invalidStreak = 0, validStreak = 0;
static unsigned long lastReadingMillis = 0;
static bool seenReading=false;
static float readingRateHz = 0;

static float lastDistinctValue = -1;
static unsigned long sameValueStreakStart = 0;
static bool frozenFlag = false;

static unsigned long lastTickMillis = 0;
static uint64_t protectionMs = 0, pauseMs = 0, estopMs = 0;
static uint64_t armedDurationMs = 0, longestArmedMs = 0, eligibleMs=0;
static bool wasEligible=false;
static bool wasArmed = false;

static unsigned long wifiConnectedSince = 0, lastReconnect = 0;

static void checkDayRollover() {
  time_t t = time(nullptr);
  if (t < 100000) return; // not synced yet
  int day = localtime(&t)->tm_yday;
  if (lastDay == -1) { lastDay = day; return; }
  if (day != lastDay) {
    lastDay = day;
    minDist = -1; maxDist = -1; avgAccum = 0; avgCount = 0;
    todayIntrusions = 0; todayAlerts = 0;
  }
}

void begin() {
  lastTickMillis = millis();
}

void recordSensorReading(float distanceCm, bool valid) {
  checkDayRollover();

  unsigned long now = millis();
  if (lastReadingMillis > 0) {
    unsigned long dt = now - lastReadingMillis;
    if (dt > 0) readingRateHz = 1000.0f / dt;
  }
  lastReadingMillis = now;
  seenReading=true;

  if (valid) {
    if(validStreak<INT_MAX) ++validStreak;
    invalidStreak = 0;
    if (minDist < 0 || distanceCm < minDist) minDist = distanceCm;
    if (maxDist < 0 || distanceCm > maxDist) maxDist = distanceCm;
    avgAccum += distanceCm; avgCount++;

    // Frozen-sensor tracking — see config.h SENSOR_FROZEN_THRESHOLD_SEC.
    if (lastDistinctValue < 0 || fabs(distanceCm - lastDistinctValue) > 0.001f) {
      lastDistinctValue = distanceCm;
      sameValueStreakStart = now;
      frozenFlag = false;
    } else if (!frozenFlag && (now - sameValueStreakStart) >= (unsigned long)SENSOR_FROZEN_THRESHOLD_SEC * 1000UL) {
      frozenFlag = true;
    }
  } else {
    if(invalidStreak<INT_MAX) ++invalidStreak;
    validStreak=0; lastDistinctValue=-1; frozenFlag=false;
  }
}

void recordState(bool armed, bool muted, bool estopActive, bool detectionEligible) {
  unsigned long now = millis();
  unsigned long dt = now - lastTickMillis;
  lastTickMillis = now;

  if (armed) protectionMs += dt; // legacy armed-time field
  const bool eligible=detectionEligible && Esg15::fresh(seenReading,now,lastReadingMillis,3000UL) && !frozenFlag && invalidStreak==0 && validStreak>=3;
  if (wasEligible && eligible && dt<=3000UL) eligibleMs+=dt;
  wasEligible=eligible;
  if (muted) pauseMs += dt;
  if (estopActive) estopMs += dt;

  if (!armed || !wasArmed) armedDurationMs=0;
  else armedDurationMs+=dt;
  if (armedDurationMs>longestArmedMs) longestArmedMs=armedDurationMs;
  wasArmed = armed;
}

void recordIntrusion() { checkDayRollover(); todayIntrusions++; }
void recordAlertSent() { checkDayRollover(); todayAlerts++; }

void recordWifiConnected() {
  unsigned long now = millis();
  if (wifiConnectedSince == 0) wifiConnectedSince = now;
  lastReconnect = now;
}

float getMinDistanceToday() { return minDist; }
float getMaxDistanceToday() { return maxDist; }
float getAvgDistanceToday() { return avgCount > 0 ? avgAccum / avgCount : -1; }

String getSensorHealth() {
  if (!seenReading) return "Unknown";
  if (!Esg15::fresh(seenReading,millis(),lastReadingMillis,3000UL)) return "Stale";
  if (invalidStreak >= 8) return "Error";
  if (frozenFlag) return "Frozen";
  if (invalidStreak > 0 || validStreak < 3) return "Warning";
  return "Good";
}

float getSensorUpdateRateHz() { return readingRateHz; }
bool isSensorFrozen() { return frozenFlag; }
uint32_t getTodayIntrusions() { return todayIntrusions; }
uint32_t getTodayAlerts() { return todayAlerts; }
uint64_t getProtectionTimeMs() { return protectionMs; }
uint64_t getDetectionEligibleTimeMs() { return eligibleMs; }
uint64_t getPauseTimeMs() { return pauseMs; }
uint64_t getEstopTimeMs() { return estopMs; }
uint64_t getLongestArmedMs() { return longestArmedMs; }
unsigned long getWifiConnectedSinceMillis() { return wifiConnectedSince; }
unsigned long getLastReconnectMillis() { return lastReconnect; }

void resetAll() {
  minDist = -1; maxDist = -1; avgAccum = 0; avgCount = 0;
  lastDay = -1;
  todayIntrusions = 0; todayAlerts = 0;
  invalidStreak = 0; validStreak = 0;
  lastReadingMillis = 0; seenReading=false; readingRateHz = 0;
  lastDistinctValue = -1; sameValueStreakStart = 0; frozenFlag = false;
  lastTickMillis = millis();
  protectionMs = 0; pauseMs = 0; estopMs = 0; eligibleMs=0; wasEligible=false;
  armedDurationMs = 0; longestArmedMs = 0; wasArmed = false;
  wifiConnectedSince = 0; lastReconnect = 0;
  Serial.println(F("[STATS] All counters cleared (factory reset)."));
}

}
