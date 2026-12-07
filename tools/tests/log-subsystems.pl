#!/usr/bin/env perl
# SPDX-License-Identifier: GPL-2.0-only
use strict;
use warnings;
use File::Temp qw(tempdir);
use File::Path qw(make_path);
use Cwd qw(abs_path getcwd);
use File::Basename qw(dirname);
use Test::More;

my $root = abs_path(dirname(__FILE__) . '/../..');
my $generator = "$root/tools/releng-log-subsystems.pl";
my $temp = tempdir(CLEANUP => 1);
make_path("$temp/rrclient", "$temp/rrserver", "$temp/fwdsp");
open my $c, '>', "$temp/rrclient/a.c" or die $!;
print {$c} qq{Log(LOG_INFO, "audio.rx", "first");\nLog(LOG_DEBUG, "audio.rx", "again");\n};
close $c;
open my $h, '>', "$temp/rrserver/b.h" or die $!;
print {$h} qq{Log(LOG_WARN, "server.auth", "warning");\n};
close $h;
open my $d, '>', "$temp/fwdsp/c.c" or die $!;
print {$d} qq{Log(LOG_INFO, "audio.rx", "duplicate");\n};
close $d;
my $cwd = getcwd();
chdir $temp or die $!;
open my $pipe, '-|', $^X, $generator or die $!;
local $/;
my $output = <$pipe>;
close $pipe or die "generator failed";
chdir $cwd or die $!;
my @items = $output =~ /^\s+"([^"]+)",/mg;
is_deeply(\@items, ['audio.rx', 'server.auth'], 'sorted, deduplicated and scans headers');
like($output, qr/rr_log_subsystems\[\]/, 'generated C header contains catalog');
done_testing();
