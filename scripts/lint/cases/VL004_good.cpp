// lint_case: VL004 good example
int handle() {
  try {
    throw 1;
  } catch (int code) {
    return code;
  }
}
