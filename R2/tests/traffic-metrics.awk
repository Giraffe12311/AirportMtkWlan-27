function parse_fields(line, key,    i, pair, parts) {
    for (i = 1; i <= NF; i++) {
        split($i, parts, "=")
        if (parts[1] == key) return substr($i, length(key) + 2)
    }
    return ""
}

function integer(value) {
    return value ~ /^-?[0-9]+$/ ? value + 0 : -999999999
}

function number(value) {
    return value ~ /^-?[0-9]+([.][0-9]+)?$/ ? value + 0 : -999999999
}

function rate_code(value,    text) {
    text = tolower(value)
    if (text == "0x004b") return 6
    if (text == "0x004a") return 12
    if (text == "0x004e") return 18
    if (text == "0x0049") return 24
    if (text == "0x004d") return 36
    if (text == "0x0048") return 48
    if (text == "0x004c") return 54
    return -1
}

function add_rate(value,    rate) {
    rate = rate_code(value)
    if (rate < 0) {
        invalid = 1
        return ""
    }
    if (!(rate in rate_count)) {
        rate_count[rate] = 0
        rates = rates ? rates "," rate : "" rate
    }
    rate_count[rate]++
    if (rate > max_rate) max_rate = rate
    return rate
}

BEGIN {
    expected += 0
    wanted_count = split(expect_rates, wanted, ",")
}

$1 == "MTK_PROBE" {
    stage = $2
    id = integer(parse_fields($0, "id"))
    seq = integer(parse_fields($0, "seq"))
    pid = integer(parse_fields($0, "pid"))
    errors = integer(parse_fields($0, "errors"))
    if (id < 0 || seq < 0 || pid < 0 || errors < 0 || (expected && seq >= expected)) {
        invalid = 1
        next
    }
    key = id ":" pid
    if ((seq in probe_key) && probe_key[seq] != key) invalid = 1
    probe_key[seq] = key
    probe_seen[seq, stage] = 1
    if (stage == "status") {
        probe_status++
        if (errors > 0) probe_tx_errors++
    }
    if (stage == "sent") probe_sent++
    if (stage == "rx") probe_rx++
    if (stage == "write") probe_write++
    next
}

$1 == "MTK_RTT" {
    rtts++
    seq = integer(parse_fields($0, "seq"))
    txs = integer(parse_fields($0, "txs_us"))
    local = integer(parse_fields($0, "local_us"))
    after = integer(parse_fields($0, "after_us"))
    reply = integer(parse_fields($0, "reply_us"))
    write = integer(parse_fields($0, "write_us"))
    rate = parse_fields($0, "rate")
    errors = integer(parse_fields($0, "errors"))
    if (seq < 0 || local < 0 || after < 0 || write < 0)
        invalid = 1
    if (!(seq in gateway_seq)) {
        gateway_seq[seq] = 1
        gateway_replies++
    }
    if (txs >= 0) {
        txs_valid++
        txs_sum += txs
        if (txs_valid == 1 || txs < txs_min) txs_min = txs
        if (txs > txs_max) txs_max = txs
    } else {
        txs_invalid++
    }
    if (errors < 0) invalid = 1
    if (errors > 0) rtt_tx_errors++
    if (reply >= 0) {
        reply_valid++
        reply_sum += reply
    }
    local_sum += local
    after_sum += after
    if (errors == 0 && txs >= 0 && reply >= 0) {
        txs_success++
        add_rate(rate)
    }
    next
}

$1 == "MTK_RATE_CHANGE" {
    changes++
    from = parse_fields($0, "from")
    to = parse_fields($0, "to")
    rate_changes = rate_changes ? rate_changes "," from "->" to : from "->" to
    rate_seen[to] = 1
    next
}

$1 == "MTK_RATE_SAMPLE" {
    rate_samples++
    if (parse_fields($0, "status") == "tx_error") tx_error_samples++
    rate_seen[parse_fields($0, "mbps")] = 1
    next
}

$1 == "MTK_RATE_STATE" {
    state_mbps = parse_fields($0, "mbps")
    state_max = parse_fields($0, "max_mbps")
    rate_seen[state_mbps] = 1
    rate_seen[state_max] = 1
    next
}

$1 == "MTK_ADAPT" {
    adapt_samples = integer(parse_fields($0, "samples"))
    adapt_matched = integer(parse_fields($0, "matched"))
    adapt_accepted = integer(parse_fields($0, "accepted"))
    adapt_errors = integer(parse_fields($0, "errors"))
    adapt_expired = integer(parse_fields($0, "expired"))
    adapt_mismatch = integer(parse_fields($0, "mismatch"))
    adapt_changes = integer(parse_fields($0, "changes"))
    adapt_up = integer(parse_fields($0, "up"))
    adapt_down = integer(parse_fields($0, "down"))
    adapt_pending = integer(parse_fields($0, "pending"))
    next
}

$1 == "MTK_TXS_LATE" {
    late++
    next
}

$1 == "MTK_TXS_UNMATCHED" {
    unmatched++
    next
}

$1 == "转发统计" {
    queue = parse_fields($0, "排队")
    peak = parse_fields($0, "峰值")
    blocked = parse_fields($0, "写入受阻")
    dropped = parse_fields($0, "丢弃")
    waits = parse_fields($0, "TX等待")
    polls = parse_fields($0, "TX轮询")
    peak_poll = parse_fields($0, "TX最长轮询")
    next
}

END {
    for (seq in probe_key) {
        if (probe_seen[seq, "status"] && probe_seen[seq, "sent"] &&
            probe_seen[seq, "rx"] && probe_seen[seq, "write"])
            probe_complete++
        else
            invalid = 1
    }
    for (i = 1; i <= wanted_count; i++) {
        rate = wanted[i] + 0
        if (rate <= 0) continue
        if (!(rate in rate_count)) missing_rates = missing_rates ? missing_rates "," rate : "" rate
    }
    if (probe_tx_errors > 0 || rtt_tx_errors > 0 || tx_error_samples > 0 ||
        adapt_errors > 0 || adapt_expired > 0 || adapt_mismatch > 0 || adapt_pending > 1)
        invalid = 1
    if (rtts == 0 || txs_valid == 0 || txs_success == 0) invalid = 1
    if (missing_rates) invalid = 1

    printf "TRAFFIC_METRICS phase=%s probes_status=%d probes_complete=%d probe_sent=%d probe_rx=%d probe_write=%d probe_tx_errors=%d rtt_tx_errors=%d gateway_replies=%d txs_valid=%d txs_success=%d txs_invalid=%d txs_avg_us=%.3f txs_min_us=%s txs_max_us=%s reply_avg_us=%.3f local_avg_us=%.3f after_avg_us=%.3f late=%d unmatched=%d rate_samples=%d tx_error_samples=%d rate_changes=%s rates=%s max_rate=%d adapt_samples=%d adapt_matched=%d adapt_accepted=%d adapt_errors=%d adapt_expired=%d adapt_mismatch=%d adapt_changes=%d adapt_up=%d adapt_down=%d adapt_pending=%d queue=%s queue_peak=%s blocked=%s dropped=%s tx_waits=%s tx_polls=%s tx_peak_poll=%s missing_rates=%s result=%s\n",
           phase, probe_status, probe_complete, probe_sent, probe_rx, probe_write,
           probe_tx_errors, rtt_tx_errors, gateway_replies, txs_valid, txs_success, txs_invalid,
           (txs_valid ? txs_sum / txs_valid : 0),
           (txs_valid ? txs_min : "NA"), (txs_valid ? txs_max : "NA"),
           (reply_valid ? reply_sum / reply_valid : 0),
           (rtts ? local_sum / rtts : 0), (rtts ? after_sum / rtts : 0),
           late, unmatched, rate_samples, tx_error_samples,
           (rate_changes ? rate_changes : "none"), (rates ? rates : "none"), max_rate,
           adapt_samples, adapt_matched, adapt_accepted, adapt_errors, adapt_expired, adapt_mismatch,
           adapt_changes, adapt_up, adapt_down, adapt_pending,
           (queue != "" ? queue : "NA"), (peak != "" ? peak : "NA"),
           (blocked != "" ? blocked : "NA"), (dropped != "" ? dropped : "NA"),
           (waits != "" ? waits : "NA"), (polls != "" ? polls : "NA"),
           (peak_poll != "" ? peak_poll : "NA"),
           (missing_rates ? missing_rates : "none"), (invalid ? "fail" : "ok")
    if (invalid) exit 1
}
