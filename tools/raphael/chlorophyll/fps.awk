/^sweet_fb / {
    samples++
    for (i = 1; i <= NF; i++) {
        split($i, pair, "=")
        if (pair[2] ~ /^[0-9]+$/) {
            counts[samples, pair[1]] = pair[2] + 0
        }
    }
    next
}
{ status = status $0 "\n" }
END {
    n = split("swaps scanout_frames scanout_latched copy_frames zc_frames gpu_drops", keys)
    if (samples != 2 || seconds <= 0) {
        print "Expected two framebuffer samples and a positive duration." > "/dev/stderr"
        exit 1
    }
    for (i = 1; i <= n; i++) {
        key = keys[i]
        if (!((1, key) in counts) || !((2, key) in counts) || counts[2, key] < counts[1, key]) {
            print "Missing or reset framebuffer counter: " key > "/dev/stderr"
            exit 1
        }
    }
    if ((1, "up_s") in counts && (2, "up_s") in counts &&
        counts[2, "up_s"] - counts[1, "up_s"] >= seconds) {
        seconds = counts[2, "up_s"] - counts[1, "up_s"]
    }
    printf "Over ~%g seconds (counts and rates, not panel refresh Hz):\n", seconds
    for (i = 1; i <= n; i++) {
        key = keys[i]
        delta = counts[2, key] - counts[1, key]
        printf "%-16s %5d  %6.2f/s\n", key, delta, delta / seconds
    }
    printf "%s", status
}
