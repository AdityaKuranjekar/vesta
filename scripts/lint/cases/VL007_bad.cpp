// lint_case: VL007 bad example
void flaky_wait() {
  std::this_thread::sleep_for(std::chrono::milliseconds(10));
}
