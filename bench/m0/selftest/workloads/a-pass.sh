# image: none
# kind: baseline
# privileged: no
read -r x && fail "stdin leaked into the workload: $x"
core sleep 0.2
metric answer 42
pass "fine"
