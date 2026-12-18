#!/usr/bin/perl
# timeout.pl SECONDS COMMAND...: run COMMAND in its own process group;
# SIGKILL the group after SECONDS.
# exec under alarm() is no use for linoxs: the kernel's timer is SIGALRM, so
# linoxs handles that signal. Exit status: COMMAND's, 124 on timeout, or
# 128+signal if it died of one. TERM, INT and HUP sent to timeout.pl are
# passed on to the group, so killing the wrapper stops the command.
use strict;
use POSIX ":sys_wait_h";
my $secs = shift;
my $pid = fork() // die "fork: $!";
if (!$pid) { setpgrp(0, 0); exec @ARGV or die "exec $ARGV[0]: $!"; }
$SIG{$_} = eval "sub { kill '$_', -\$pid }" for qw(TERM INT HUP);
my $deadline = time + $secs;
while (1) {
	my $r = waitpid($pid, WNOHANG);
	if ($r == $pid) {
		exit(WIFSIGNALED($?) ? 128 + WTERMSIG($?) : WEXITSTATUS($?));
	}
	if (time >= $deadline) {
		kill 'KILL', -$pid;	# the whole group: pipelines too
		waitpid($pid, 0);
		print STDERR "timeout.pl: killed after ${secs}s\n";
		exit 124;
	}
	select(undef, undef, undef, 0.1);
}
