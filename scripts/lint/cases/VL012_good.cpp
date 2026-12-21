// lint_case: VL012 good example
void emit_good(int tenant_id, int bytes) {
  VESTA_LOG_INFO("request", tenant_id, bytes);
}
