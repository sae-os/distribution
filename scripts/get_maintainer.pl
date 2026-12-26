#!/usr/bin/env perl
# Print who looks after the files that a patch changes, from MAINTAINERS.
use strict;
use warnings;
use Cwd qw(getcwd realpath);
use File::Basename qw(dirname);
use File::Spec;
use Getopt::Long qw(:config no_auto_abbrev);

my $usage = <<'END';
Usage: get_maintainer.pl [OPTIONS] PATCH...
       get_maintainer.pl [OPTIONS] -f FILE...
       get_maintainer.pl --self-test

Print the maintainers and the mailing list for the files that each PATCH
changes, or for each FILE.

  -f, --file       the arguments are source files, not patches
  --repo NAME      the patches are for sources/NAME (default: the name in
                   "[PATCH NAME]", then the repository of this directory)
  --no-m           leave out the maintainers
  --no-l           leave out the mailing lists
  --no-rolestats   print only the addresses, as git send-email needs them
  --self-test      check MAINTAINERS itself
  -h, --help       print this help
END

my ($from_file, $repo, $self_test, $help);
my ($show_people, $show_lists, $show_roles) = (1, 1, 1);
GetOptions(
    'f|file'     => \$from_file,
    'repo=s'     => \$repo,
    'm!'         => \$show_people,
    'l!'         => \$show_lists,
    'rolestats!' => \$show_roles,
    'self-test'  => \$self_test,
    'h|help'     => \$help,
) or die $usage;
if ($help) {
    print $usage;
    exit 0;
}

my $root = dirname(dirname(realpath(__FILE__)));
my @entries = read_entries("$root/MAINTAINERS");
my %repos = map { m{^sources/([^/]+)/} ? ($1 => 1) : () } map { @{ $_->{F} } } @entries;
exit self_test() if $self_test;
die $usage unless @ARGV;
die "get_maintainer.pl: no repository named '$repo'\n" if defined $repo && !$repos{$repo};

my @paths = $from_file ? map { workspace_path($_) } @ARGV : map { patch_paths($_) } @ARGV;
my (@order, %roles);
for my $path (@paths) {
    my $entry = entry_for($path);
    note($_, "maintainer:$entry->{name}") for $show_people ? @{ $entry->{M} } : ();
    note($_, "open list:$entry->{name}")  for $show_lists  ? @{ $entry->{L} } : ();
}
for my $address (@order) {
    print $address, $show_roles ? ' (' . join(',', @{ $roles{$address} }) . ')' : '', "\n";
}

sub note {
    my ($address, $role) = @_;
    push @order, $address unless $roles{$address};
    push @{ $roles{$address} }, $role unless grep { $_ eq $role } @{ $roles{$address} };
}

# An entry is a line with its name, then "X:<tab>value" lines, then a blank
# line. The description above the list has no such lines at the left margin.
sub read_entries {
    my ($file) = @_;
    open my $in, '<', $file or die "get_maintainer.pl: $file: $!\n";
    my (@found, $previous, $entry);
    while (my $line = <$in>) {
        chomp $line;
        if ($line =~ /^([A-Z]):\t(.+)$/) {
            if (!$entry) {
                $entry = { name => $previous, map { $_ => [] } qw(M L S T F) };
                push @found, $entry;
            }
            push @{ $entry->{$1} }, $2;
        } else {
            undef $entry;
        }
        $previous = $line;
    }
    return @found;
}

# The entry with the longest matching path. THE REST has "./" and takes what
# nobody else does.
sub entry_for {
    my ($path) = @_;
    my ($best, $length) = (undef, -1);
    for my $entry (@entries) {
        for my $pattern (@{ $entry->{F} }) {
            next unless $pattern eq './' || matches($pattern, $path);
            my $size = $pattern eq './' ? 0 : length $pattern;
            ($best, $length) = ($entry, $size) if $size > $length;
        }
    }
    return $best // die "get_maintainer.pl: no entry covers $path\n";
}

sub matches {
    my ($pattern, $path) = @_;
    my $regex = join '[^/]*', map { quotemeta } split /\*/, $pattern, -1;
    return $pattern =~ m{/$} ? $path =~ /^$regex/ : $path =~ /^$regex$/;
}

# A file argument relative to the workspace.
sub workspace_path {
    my ($file) = @_;
    my $path = realpath($file);
    die "get_maintainer.pl: $file: no such file\n" unless defined $path && -e $path;
    my $relative = File::Spec->abs2rel($path, $root);
    die "get_maintainer.pl: $file is outside $root\n" if $relative =~ m{^\.\.(/|$)};
    return -d $path ? "$relative/" : $relative;
}

# The files a patch changes. A cover letter changes none: it goes to THE REST.
sub patch_paths {
    my ($file) = @_;
    open my $in, '<', $file or die "get_maintainer.pl: $file: $!\n";
    my ($subject, $in_subject, %seen, @changed) = ('', 0);
    while (my $line = <$in>) {
        if ($line =~ /^Subject:\s*(.*)/ && $subject eq '') {
            ($subject, $in_subject) = ($1, 1);
        } elsif ($in_subject && $line =~ /^\s+(\S.*)/) {
            $subject .= " $1";
        } else {
            $in_subject = 0;
        }
        next unless $line =~ m{^diff --git a/(\S+) b/(\S+)$};
        push @changed, grep { !$seen{$_}++ } $1, $2;
    }
    if (!@changed) {
        die "get_maintainer.pl: $file is not a patch (use -f for source files)\n" if $subject eq '';
        return ('.');
    }
    my $prefix = patch_prefix($subject);
    return map { "$prefix$_" } @changed;
}

sub patch_prefix {
    my ($subject) = @_;
    return "sources/$repo/" if defined $repo;
    if ($subject =~ /^\[([^\]]*)\]/) {
        for my $word (split ' ', $1) {
            return '' if $word eq 'distribution';
            return "sources/$word/" if $repos{$word};
        }
    }
    my $here = File::Spec->abs2rel(realpath(getcwd()), $root);
    return $here =~ m{^sources/([^/]+)} && $repos{$1} ? "sources/$1/" : '';
}

# Every entry is complete and in order, and every path exists. Repositories
# that are not checked out are left out.
sub self_test {
    my ($errors, %seen, %skipped) = (0);
    my $complain = sub { print "MAINTAINERS: $_[0]\n"; $errors++ };
    my $previous = '';
    for my $entry (@entries) {
        my $name = $entry->{name};
        for my $field (qw(M L S F)) {
            $complain->("$name has no $field: line") unless @{ $entry->{$field} };
        }
        $complain->("$name should come before $previous") if $name ne 'THE REST' && $name lt $previous;
        $previous = $name;
        for my $pattern (@{ $entry->{F} }) {
            $complain->("$pattern is in both $seen{$pattern} and $name") if $seen{$pattern};
            $seen{$pattern} = $name;
            if ($pattern =~ m{^sources/([^/]+)/} && !-e "$root/sources/$1/.git") {
                $skipped{$1} = 1;
                next;
            }
            my @found = $pattern =~ /\*/ ? glob(quotemeta($root) . "/$pattern") : grep { -e } "$root/$pattern";
            $complain->("$name: $pattern does not exist") unless @found;
        }
    }
    $complain->('THE REST must be the last entry') unless $previous eq 'THE REST';
    print 'Not checked out, so not checked: ', join(', ', sort keys %skipped), "\n" if %skipped;
    printf "MAINTAINERS: %d entries, %d paths, %d errors\n", scalar @entries, scalar keys %seen, $errors;
    return $errors ? 1 : 0;
}
