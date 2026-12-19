bool sync_file(FILE *file) {
    return file != nullptr && fflush(file) == 0 && fsync(fileno(file)) == 0;
}
