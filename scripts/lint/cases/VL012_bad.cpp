// lint_case: VL012 bad example
void emit_bad(const char* token) {
  VESTA_LOG_INFO("auth failed", token);
}
