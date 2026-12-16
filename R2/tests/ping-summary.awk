BEGIN {
    expected += 0
    summaries = 0
    rtt_lines = 0

    if (expected <= 0) {
        print "MTK_PING invalid_or_incomplete=1 reason=bad-expected"
        exit 10
    }
}

/^[0-9]+ packets transmitted, [0-9]+ packets received,/ {
    summaries++
    sent = $1 + 0
    received = $4 + 0
}

/^round-trip min\/avg\/max\/stddev = [0-9.]+\/[0-9.]+\/[0-9.]+\/[0-9.]+ ms$/ {
    rtt_lines++
    split($4, values, "/")
    for (i = 1; i <= 4; i++)
        if (values[i] !~ /^[0-9]+([.][0-9]+)?$/) invalid = 1
    rtt = $4
}

END {
    malformed = summaries != 1 || sent != expected || received < 0 || received > sent ||
                (received > 0 && (rtt_lines != 1 || invalid))
    if (malformed) {
        printf "MTK_PING invalid_or_incomplete=1 expected=%d summaries=%d sent=%d received=%d rtt_lines=%d\n",
               expected, summaries, sent, received, rtt_lines
        exit 9
    }
    printf "MTK_PING expected=%d sent=%d received=%d missing=%d min_avg_max_stddev_ms=%s result=%s\n",
           expected, sent, received, sent - received, (received ? rtt : "NA"),
           (received == sent ? "ok" : "loss")
    if (received != sent) exit 8
}
