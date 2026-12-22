// lint_case: VL002 good example
void flush_via_fs(auto& file, auto& fs) {
  file.sync_data();
  fs->rename("a", "b");
}
Status CrashFs::rename(const std::string& from, const std::string& to) { return inner_.rename(from, to); }
Status unlink(const std::string& path) override { return inner_.unlink(path); }
