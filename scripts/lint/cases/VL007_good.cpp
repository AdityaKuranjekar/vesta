// lint_case: VL007 good example
void deterministic_wait(auto& fake_clock) {
  fake_clock.advance_ms(10);
}
