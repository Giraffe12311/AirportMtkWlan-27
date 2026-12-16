function value(line, key,    i, pair) {
    for (i = 2; i <= NF; i++) {
        split($i, pair, "=")
        if (pair[1] == key) return substr($i, length(key) + 2)
    }
    return ""
}

function integer(text) {
    return text ~ /^-?[0-9]+$/ ? text + 0 : -999999999
}

function mbps(code) {
    code = tolower(code)
    if (code == "0x004b") return 6
    if (code == "0x004a") return 12
    if (code == "0x004e") return 18
    if (code == "0x0049") return 24
    if (code == "0x004d") return 36
    if (code == "0x0048") return 48
    if (code == "0x004c") return 54
    return 0
}

function add_rate(rate) {
    if (!rate || (rate in seen)) return
    seen[rate] = 1
    rates = rates ? rates "," rate : "" rate
}

function valid_rate(rate) {
    return rate == 6 || rate == 12 || rate == 18 || rate == 24 ||
           rate == 36 || rate == 48 || rate == 54
}

BEGIN {
    wanted_count = split(expect_rates, wanted, ",")
    if (wanted_count < 1) invalid = 1
    for (i = 1; i <= wanted_count; i++)
        if (!valid_rate(wanted[i] + 0)) invalid = 1
}

$1 == "MTK_RATE_SAMPLE" && value($0, "status") == "ok" {
    code = value($0, "code")
    reported = value($0, "mbps")
    rate = mbps(code)
    if (!rate || reported == "" || reported != rate) {
        invalid = 1
    } else {
        successes++
        add_rate(rate)
    }
    next
}

$1 == "MTK_RTT" {
    txs = integer(value($0, "txs_us"))
    reply = integer(value($0, "reply_us"))
    errors = integer(value($0, "errors"))
    if (txs < 0 || reply < 0 || errors < 0) {
        invalid = 1
    } else if (errors == 0) {
        rate = mbps(value($0, "rate"))
        if (!rate) invalid = 1
        else {
            successes++
            add_rate(rate)
        }
    }
    next
}

END {
    for (i = 1; i <= wanted_count; i++) {
        rate = wanted[i] + 0
        if (rate > 0 && !(rate in seen))
            missing = missing ? missing "," rate : "" rate
    }
    if (successes == 0 || missing || invalid) result = "fail"
    else result = "ok"
    printf "TXS_RATE_COVERAGE rates=%s successes=%d missing=%s result=%s\n",
           (rates ? rates : "none"), successes, (missing ? missing : "none"), result
    if (result != "ok") exit 1
}
