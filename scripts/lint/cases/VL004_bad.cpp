// lint_case: VL004 bad example
void swallow() {
  try {
    throw 1;
  } catch (...) {
  }
}
