#pragma once

#include <Arduino.h>
#include <functional>

// Runs fn inside loop(), where all control state lives, and waits for it.
// From loopTask itself fn runs right away. False if the queue is full or loop()
// did not get to it within timeoutMs; fn is then cancelled and never runs. Also false if
// fn ran out of memory: what it changed before that stays, so build the response last.
bool runInLoop(std::function<void()> fn, uint32_t timeoutMs = 2000);

void loopRunQueued();
