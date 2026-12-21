# SPDX-License-Identifier: GPL-2.0
. /t/sh.inc
cp /t/*.java /t/bin/*.class /tmp/; cd /tmp
took java_startup 5 java -cp /tmp Hello
took java_javac 1 javac -d /tmp/o Bench.java
java -Xmx2g -cp /tmp Bench
