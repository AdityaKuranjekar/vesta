// lint_case: VL002 bad example
int flush_raw(int fd) {
  return fsync(fd);
}
