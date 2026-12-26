#!/usr/bin/env perl
# Check patches for mistakes that the build and rustfmt do not find.
use strict;
use warnings;
use Cwd qw(realpath);
use Encode qw(decode);
use File::Basename qw(dirname);
use Getopt::Long qw(:config no_auto_abbrev bundling);

my $usage = <<'END';
Usage: checkpatch.pl [OPTIONS] PATCH...
       checkpatch.pl [OPTIONS] -g REVISION...

Check each PATCH ("-" reads standard input), or each commit in REVISION of the
repository in this directory, such as "HEAD" or "origin/main..".

  -g, --git     the arguments are commits, not files
  -q, --quiet   print nothing for patches without problems
  -h, --help    print this help

The exit status is 1 if there is an error or a warning. A warning can be
wrong: use your own judgement, and explain it in the message if it matters.
END

my $MAX_LINE = 75;    # of the subject and the message

my ($from_git, $quiet, $help);
GetOptions('g|git' => \$from_git, 'q|quiet' => \$quiet, 'h|help' => \$help) or die $usage;
if ($help) {
    print $usage;
    exit 0;
}
die $usage unless @ARGV;

my $root = dirname(dirname(realpath(__FILE__)));
my %listed = listed_paths("$root/MAINTAINERS");
my %repos = map { m{^sources/([^/]+)/} ? ($1 => 1) : () } keys %listed;
my $problems = 0;
$problems += check($_) for $from_git ? commits(@ARGV) : map { patches($_) } @ARGV;
exit($problems ? 1 : 0);

sub listed_paths {
    my ($file) = @_;
    open my $in, '<', $file or die "checkpatch.pl: $file: $!\n";
    return map { /^F:\t(.+)$/ ? ($1 => 1) : () } <$in>;
}

# The patches in a file, which is one message or an mbox of several.
sub patches {
    my ($file) = @_;
    my $in;
    if ($file eq '-') {
        $in = \*STDIN;
    } else {
        open $in, '<', $file or die "checkpatch.pl: $file: $!\n";
    }
    my @found = ({ name => $file, lines => [] });
    while (my $line = <$in>) {
        if ($line =~ /^From \S+ \w{3} \w{3} [ \d]\d / && @{ $found[-1]{lines} }) {
            push @found, { name => $file, lines => [] };
        }
        push @{ $found[-1]{lines} }, $line;
    }
    return @found;
}

sub commits {
    my @found;
    for my $revision (@_) {
        my @range = $revision =~ /\.\./ ? $revision : ('-1', $revision);
        open my $git, '-|', 'git', 'rev-list', '--reverse', '--no-merges', @range, '--' or die "checkpatch.pl: git: $!\n";
        chomp(my @hashes = <$git>);
        close $git or die "checkpatch.pl: no such commit: $revision\n";
        for my $hash (@hashes) {
            open my $patch, '-|', qw(git format-patch --stdout --no-signature --subject-prefix=PATCH -1), $hash
                or die "checkpatch.pl: git: $!\n";
            push @found, { name => substr($hash, 0, 12), lines => [<$patch>], local => 1 };
            close $patch or die "checkpatch.pl: git format-patch failed\n";
        }
    }
    return @found;
}

# Check one patch, print what is wrong with it and return the number of
# problems.
sub check {
    my ($patch) = @_;
    my @lines = @{ $patch->{lines} };
    my %count = (ERROR => 0, WARNING => 0);
    my @report;
    my $complain = sub {
        my ($level, $message, $where, $text) = @_;
        $count{$level}++;
        push @report, "$level: $message\n" . (defined $where ? "#$where\n" : '') . (defined $text ? "$text\n" : '') . "\n";
    };

    # The mail header.
    my ($number, $subject, $author, $folding, $format) = (0, '', '', 0, '');
    while ($number < @lines && $lines[$number] !~ /^\r?$/) {
        my $line = $lines[$number++];
        if ($line =~ /^Subject:\s*(.*?)\r?$/i) {
            ($subject, $folding) = ($1, 1);
        } elsif ($line =~ /^From:\s*(.*?)\r?$/i) {
            ($author, $folding) = ($1, 0);
        } elsif ($folding && $line =~ /^\s+(.*?)\r?$/) {
            $subject .= " $1";
        } else {
            $folding = 0;
            $format = $line if $line =~ /^Content-(Type|Transfer-Encoding):/i && $line =~ m{text/html|multipart|base64|quoted-printable}i;
        }
    }
    $number++;
    my $title = decode('MIME-Header', $subject);
    my $tag = $title =~ s/^\s*((?:\[[^\]]*\]\s*)+)// ? $1 : '';

    # The message, down to the "---" line, or to the diff if there is none.
    my ($body, $notes, $diffs, @signed) = (0, 0, 0);
    my ($file, $line_number, $old_left, $new_left) = ('', 0, 0, 0);
    my ($old_name, $crlf, $damaged) = ('', 0, 0);
    my (@gone, %changed);
    for (; $number < @lines; $number++) {
        my $line = $lines[$number];
        my $where = $number + 1;
        $line =~ s/\n$//;
        if ($old_left > 0 || $new_left > 0) {
            my $kind = length $line ? substr($line, 0, 1) : ' ';
            if ($kind eq '+') {
                $new_left--;
                my $place = "$where: FILE: $file:$line_number:";
                my $text = substr $line, 1;
                if ($text =~ s/\r$//) {
                    $complain->('ERROR', 'DOS line endings', $place) unless $crlf++;
                }
                $complain->('ERROR', 'trailing whitespace', $place, "+$text") if $text =~ /[ \t]$/ && $file !~ /\.patch$/;
                $complain->('ERROR', 'merge conflict marker', $place, "+$text") if $text =~ /^(<{7}|>{7})( |$)/;
                $complain->('WARNING', 'dbg! is for debugging, remove it', $place, "+$text")
                    if $file =~ /\.rs$/ && $text =~ /\bdbg!\s*\(/;
                $complain->('WARNING', 'the kernel logs with kinfo! and the like; println! is for the console', $place, "+$text")
                    if kernel_code($file, $tag, $patch) && $text =~ /(?<![\w])println!\s*\(/;
                $line_number++;
            } elsif ($kind eq '-') {
                $old_left--;
            } elsif ($kind eq ' ' || $kind eq "\r") {
                $old_left--;
                $new_left--;
                $line_number++;
            } elsif ($kind ne '\\') {
                $complain->('ERROR', 'the patch is damaged; did the mail program wrap its lines?', "$where: FILE: $file:$line_number:", $line)
                    unless $damaged++;
                ($old_left, $new_left) = (0, 0);
            }
        } elsif ($line =~ m{^diff --git a/(\S+) b/(\S+)}) {
            ($old_name, $file) = ($1, $2);
            $diffs++;
            $changed{$file} = 1;
            push @gone, $old_name if $old_name ne $file;
        } elsif ($diffs && $line =~ /^deleted file/) {
            push @gone, $old_name;
        } elsif ($diffs && $line =~ /^@@ -\d+(?:,(\d+))? \+(\d+)(?:,(\d+))? @@/) {
            ($old_left, $line_number, $new_left) = ($1 // 1, $2, $3 // 1);
        } elsif (!$diffs && $line =~ /^---\s*$/) {
            $notes = 1;
        } elsif (!$diffs && !$notes) {
            $line =~ s/\r$//;
            if ($line =~ /^From: (.*)/ && !$body) {
                $author = $1;    # the list may have replaced the one in the header
                next;
            }
            if ($line =~ /^Signed-off-by: .*<([^>]+)>\s*$/) {
                push @signed, lc $1;
                next;
            }
            $body++ if $line =~ /\S/;
            my $width = length decode('UTF-8', $line);
            $complain->('WARNING', "line of the message over $MAX_LINE characters", "$where:", $line)
                if $width > $MAX_LINE && $line =~ /\S\s+\S/ && $line !~ m{^\s|://};
        }
    }
    my $cover = !$diffs && $tag =~ m{\b0+/\d+};
    my $name = $title ne '' ? "$patch->{name}: $title" : $patch->{name};
    binmode STDOUT, ':encoding(UTF-8)';

    if (!$diffs && !$cover) {
        $complain->('ERROR', 'there is no patch in this file; is it an attachment?');
    }
    $complain->('ERROR', 'the patch is cut off') if $old_left > 0 || $new_left > 0;
    $complain->('WARNING', 'send plain text: this format can change the patch', undef, $format =~ s/\s+$//r) if $format ne '';
    if ($subject eq '') {
        $complain->('WARNING', 'no subject');
    } else {
        $complain->('WARNING', 'name the repository in the subject, as in "[PATCH kernel]"', undef, $tag)
            unless $patch->{local} || grep { $repos{$_} || $_ eq 'distribution' } split /[\s\[\]]+/, $tag;
        $complain->('WARNING', "subject over $MAX_LINE characters", undef, $title) if length $title > $MAX_LINE;
        $complain->('WARNING', 'the subject ends with a period', undef, $title) if $title =~ /\.$/;
        $complain->('WARNING', 'start the subject with the part it changes, as in "ext2: ..."', undef, $title)
            unless $cover || $title =~ /^[^\s:][^:]*: \S/;
        $complain->('WARNING', 'fill in the cover letter') if $cover && $title =~ /\*\*\* SUBJECT HERE/;
    }
    $complain->('WARNING', 'the message does not say why') if $diffs && !$body;
    if ($diffs && !@signed) {
        $complain->('ERROR', 'no "Signed-off-by: Name <email>" line, add it with "git commit --amend -s"');
    } elsif ($diffs) {
        my ($address) = $author =~ /([^\s<>]+@[^\s<>]+)/;
        $complain->('ERROR', 'the author has not signed off the patch', undef, "From: $author")
            unless defined $address && grep { $_ eq lc $address } @signed;
    }

    my $repo = repository($tag, $patch);
    if ($repo eq '') {
        $complain->('WARNING', 'the maintainer updates the commits of the repositories after merging', undef, $_)
            for grep { $changed{$_} } qw(manifest.lock manifest.sexp);
    }
    for my $path (@gone) {
        next if $repo eq '' && $changed{MAINTAINERS};
        $complain->('WARNING', 'MAINTAINERS lists a file that is gone, update it', undef, "$repo$path") if $listed{"$repo$path"};
    }

    my $total = $count{ERROR} + $count{WARNING};
    return 0 if $quiet && !$total;
    print '-' x 72, "\n$name\n", '-' x 72, "\n", @report;
    printf "total: %d errors, %d warnings\n\n", $count{ERROR}, $count{WARNING};
    return $total;
}

# "sources/NAME/" of the repository that a patch is for, or nothing for the
# distribution.
sub repository {
    my ($tag, $patch) = @_;
    for my $word (split /[\s\[\]]+/, $tag) {
        return "sources/$word/" if $repos{$word};
    }
    return '' unless $patch->{local};
    my $top = `git rev-parse --show-toplevel`;
    return $top =~ m{/sources/([^/\n]+)$} && $repos{$1} ? "sources/$1/" : '';
}

# Kernel code that has no business with the console.
sub kernel_code {
    my ($file, $tag, $patch) = @_;
    return 0 unless $file =~ m{^src/.*\.rs$} && $file !~ m{^src/(shell/|boot_test/|main\.rs|fatal\.rs|fault_tests\.rs)};
    return ($patch->{repo} //= repository($tag, $patch)) eq 'sources/kernel/';
}
