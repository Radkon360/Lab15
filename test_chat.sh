#!/bin/bash
# Name: Konrad Swierczek
# Assignment: CPE-2600 Lab 15 - Final Project (mqchat)
# Section: 123
# Description: Automatic test. Starts two chat programs, feeds them typed
#              input from a script, and checks what each one received.
#              Uses the made-up users "testa" and "testb" so it does not
#              touch a real chat.
#
#   Usage: ./test_chat.sh            (or: make test)
#          CHAT="valgrind -q ./chat" ./test_chat.sh   (memory check)

CHAT=${CHAT:-./chat}
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
fail=0

# check <file> <text that must be in the file> <description>
check() {
    if grep -q -F -- "$2" "$1"; then
        echo "PASS: $3"
    else
        echo "FAIL: $3"
        fail=1
    fi
}

# Remove any leftover queues from an earlier run
cleanup_queues() {
    echo "/quit" | $CHAT -n testa -p testb -c -l "$TMP/clean_a.log" > /dev/null 2>&1
    echo "/quit" | $CHAT -n testb -p testa -c -l "$TMP/clean_b.log" > /dev/null 2>&1
}
cleanup_queues

echo "== Test 1: messages wait in the queue for an absent user, urgent first"
# testa sends three messages while testb is not running, then leaves
printf 'first\nsecond\n!URGENT third\n/quit\n' | \
    $CHAT -n testa -p testb -c -l "$TMP/a1.log" > "$TMP/a1.out" 2>&1
check "$TMP/a1.out" "not online" "testa is told testb is not online"

# testb starts later (no -c, so the waiting messages are kept) and replies
( sleep 2; echo "reply to you"; sleep 1 ) | \
    $CHAT -n testb -p testa -l "$TMP/b1.log" > "$TMP/b1.out" 2>&1
check "$TMP/b1.out" "testa: first" "testb received the first message"
check "$TMP/b1.out" "testa: second" "testb received the second message"
check "$TMP/b1.out" "URGENT testa: URGENT third" "testb received the urgent message"
urgent_line=$(grep -n -F "URGENT testa: URGENT third" "$TMP/b1.out" | head -1 | cut -d: -f1)
first_line=$(grep -n -F "testa: first" "$TMP/b1.out" | head -1 | cut -d: -f1)
if [ -n "$urgent_line" ] && [ -n "$first_line" ] && [ "$urgent_line" -lt "$first_line" ]; then
    echo "PASS: the urgent message was delivered before the normal ones"
else
    echo "FAIL: the urgent message was delivered before the normal ones"
    fail=1
fi
check "$TMP/b1.out" "testa left the chat" "testb saw that testa left"
cleanup_queues

echo "== Test 2: live two-way chat"
( sleep 1.5; echo "hello testb"; sleep 2; echo "/history"; sleep 1.5; echo "/quit" ) | \
    $CHAT -n testa -p testb -c -l "$TMP/a2.log" > "$TMP/a2.out" 2>&1 &
pid_a=$!
sleep 0.4
( sleep 2.5; echo "hi testa"; sleep 2.5; echo "/quit" ) | \
    $CHAT -n testb -p testa -c -l "$TMP/b2.log" > "$TMP/b2.out" 2>&1 &
pid_b=$!
wait $pid_a; status_a=$?
wait $pid_b; status_b=$?

check "$TMP/a2.out" "testb: hi testa" "testa received testb's message"
check "$TMP/b2.out" "testa: hello testb" "testb received testa's message"
check "$TMP/a2.out" "testb joined the chat" "testa saw testb join"
check "$TMP/b2.out" "testa is online" "testb learned testa was online"
check "$TMP/a2.out" "testa: hello testb" "/history shows the sent message"
check "$TMP/a2.log" "testb: hi testa" "the transcript file has the received message"
check "$TMP/a2.log" "testa: hello testb" "the transcript file has the sent message"
if [ $status_a -eq 0 ] && [ $status_b -eq 0 ]; then
    echo "PASS: both programs exited normally"
else
    echo "FAIL: both programs exited normally (status $status_a and $status_b)"
    fail=1
fi
cleanup_queues

echo "== Test 3: bad arguments are rejected"
for args in "-n testa" "-n testa -p testa" "-n bad!name -p testb" "-p testb"; do
    if $CHAT $args < /dev/null > /dev/null 2>&1; then
        echo "FAIL: '$args' should have been rejected"
        fail=1
    else
        echo "PASS: '$args' rejected"
    fi
done

echo
if [ $fail -eq 0 ]; then
    echo "ALL TESTS PASSED"
else
    echo "SOME TESTS FAILED"
fi
exit $fail
