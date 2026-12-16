/^LARGE_RESULT / {
    status = ""
    bytes = seconds = speed = -1
    effective = content = ""
    for (i = 2; i <= NF; i++) {
        split($i, pair, "=")
        if (pair[1] == "status") status = pair[2]
        if (pair[1] == "bytes") bytes = pair[2] + 0
        if (pair[1] == "seconds") seconds = pair[2] + 0
        if (pair[1] == "bytes_per_second") speed = pair[2] + 0
        if (pair[1] == "effective") effective = substr($i, index($i, "=") + 1)
        if (pair[1] == "content_type") content = substr($i, index($i, "=") + 1)
    }
    runs++
    if (status != "ok") failed++
    if (bytes < 0 || seconds <= 0 || speed < 0) invalid = 1
    if (effective == "" || content == "") invalid = 1
    if (runs == 1) {
        first_effective = effective
        first_content = content
    } else if (effective != first_effective || content != first_content) {
        mixed_resources = 1
    }
    total_bytes += bytes
    total_seconds += seconds
    total_speed += speed
    if (runs == 1 || seconds < min_seconds) min_seconds = seconds
    if (runs == 1 || seconds > max_seconds) max_seconds = seconds
}

END {
    if (runs == 0) invalid = 1
    if (failed > 0 || mixed_resources) invalid = 1
    printf "LARGE_PHASE phase=%s runs=%d failed=%d bytes=%d seconds=%.6f bytes_per_second=%.3f MiB_per_second=%.6f average_seconds=%.6f min_seconds=%.6f max_seconds=%.6f effective=%s content_type=%s result=%s\n",
           phase, runs, failed, total_bytes, total_seconds,
           (runs && total_seconds ? total_bytes / total_seconds : 0),
           (runs && total_seconds ? total_bytes / total_seconds / 1048576 : 0),
           (runs ? total_seconds / runs : 0), min_seconds, max_seconds,
           (first_effective != "" ? first_effective : "NA"),
           (first_content != "" ? first_content : "NA"),
           (invalid ? "fail" : "ok")
    if (invalid) exit 1
}
