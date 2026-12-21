// lint_case: VL002 good example
void flush_via_fs(auto& file, auto& fs) {
  file.sync_data();
  fs->rename("a", "b");
}
