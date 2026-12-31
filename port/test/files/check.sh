#!/bin/sh
# What the file manager does with files, asked of it in MEECHO itself:
#	check.sh PROGRAM [ARCHIVE...]
# Each line is one thing that must hold; the status is how many do not.
F=$1
HERE=$(dirname $0)
shift
SAMPLES="$*"
# With no one to ask, a question is a refusal.
exec < /dev/null
D=/tmp/files-check
export HOME=$D/home LANG=en_US.UTF-8
bad=0
rm -rf $D
mkdir -p $D/home
cd $D || exit 1

is() {		# what, got, wanted
	if [ "$2" = "$3" ]; then
		echo "ok   $1"
	else
		echo "BAD  $1: <$2>, not <$3>"
		bad=$((bad + 1))
	fi
}
yes() {		# what, command...
	what=$1; shift
	if "$@" > $D/said 2>&1; then
		echo "ok   $what"
	else
		echo "BAD  $what: $(cat $D/said)"
		bad=$((bad + 1))
	fi
}
no() {		# what, why, command...
	what=$1; why=$2; shift 2
	if "$@" > $D/said 2>&1 || ! grep -q "$why" $D/said; then
		echo "BAD  $what: $(cat $D/said)"
		bad=$((bad + 1))
	else
		echo "ok   $what"
	fi
}

mkdir a a/deep b out
echo new > a/имя.txt
echo old > b/имя.txt
echo x > a/deep/er
ln -s имя.txt a/link
no  "a taken name stops a copy"		"already"	$F cp a/имя.txt b
is  "and changes nothing"		"$(cat b/имя.txt)" old
yes "both are kept"			$F cp -k a/имя.txt b
is  "the old one"			"$(cat b/имя.txt)" old
is  "the new one"			"$(cat 'b/имя (2).txt')" new
yes "a folder is copied"		$F cp a b
is  "with what is in it"		"$(cat b/a/deep/er)" x
is  "a link stays a link"		"$(ls -l b/a/link | sed 's/.*-> //')" имя.txt
touch -t 202001020304 a/deep/er
yes "a file is replaced"		$F cp -o a/deep b/a
is  "with its date"	"$(find b/a/deep/er -newer a/имя.txt)" ""
yes "a file is moved"			$F mv -o a/имя.txt b
is  "and is there"			"$(cat b/имя.txt)" new
is  "and not here"			"$(ls a)" "$(printf 'deep\nlink')"
yes "a folder moves"			$F mv b/a out
is  "whole"				"$(cat out/a/deep/er)" x
no  "a folder does not go into itself"	""	$F mv out out/a

no  "a taken name is not given"		"taken"	$F rename out b
yes "a name is given"			$F rename out вон
yes "a folder is made"			$F mkdir new
yes "deleting takes all of a folder"	$F delete вон
is  "it is gone"			"$(ls -d вон 2>/dev/null)" ""
ln -s b to-b
yes "a link is deleted"			$F delete to-b
is  "and not what it leads to"		"$(cat b/имя.txt)" new

yes "into the trash"			$F trash b new
is  "gone"				"$(ls -d b new 2>/dev/null)" ""
yes "the trash is listed"		$F trash-list
is  "both are in it"			"$(tail -1 said)" "2 items"
yes "one comes back"			$F restore b
is  "as it was"				"$(cat b/имя.txt)" new
yes "the trash is emptied"		$F trash-empty

mkdir src src/sub out
echo text > src/имя.txt
dd if=/dev/zero bs=64k count=20 2>/dev/null | tr '\0' z > src/sub/big
for e in zip 7z tar tar.gz tar.zst; do
	yes "$e: packed"		$F pack a.$e src
	yes "$e: read as a folder"	$F ls a.$e/src
	is  "$e: with its names"	"$(grep -c имя.txt said)" 1
	yes "$e: a text seen"		$F view a.$e/src/имя.txt
	is  "$e: it is the text"	"$(cat said)" text
	yes "$e: unpacked"		$F unpack a.$e out
	yes "$e: the same"		cmp src/sub/big out/src/sub/big
	rm -rf out/src
	yes "$e: a part is taken out"	$F cp a.$e/src/sub out
	yes "$e: the same"		cmp src/sub/big out/sub/big
	rm -rf out/sub
	yes "$e: a file is put in"	$F add a.$e/src said
	yes "$e: and renamed"		$F rename a.$e/src/said ещё
	yes "$e: a folder is cut out"	$F delete a.$e/src/sub
	$F ls a.$e/src > list
	is  "$e: what is left" "$(awk '{print $NF}' list | head -2 | sort | tr '\n' ' ')" "ещё имя.txt "
	rm a.$e
done
# Locking needs random numbers, which not every machine has.
if $F pack -p abc s.zip src/имя.txt > said 2>&1; then
	yes "packed with a password"	$F unpack -p abc s.zip out
	is  "it is the text"		"$(cat out/имя.txt)" text
else
	is  "no locking without random numbers" "$(grep -c random said)" 1
fi
no  "a password is asked for"	"has a password"	$F unpack $HERE/secret.zip out
no  "a wrong one is no use"	"wrong"	$F unpack -p xyz $HERE/secret.zip out
rm -rf out/*
yes "the right one is"			$F unpack -p abc $HERE/secret.zip out
is  "it is the text"			"$(cat out/имя.txt)" тайна
rm -rf out/*

for s in $SAMPLES; do
	n=$(basename $s)
	yes "$n: read"			$F ls $s
	yes "$n: unpacked"		$F unpack $s out
	is  "$n: something came"	"$([ -n "$(ls out)" ] && echo yes)" yes
	rm -rf out/*
done

# Stopped in the middle: nothing half done stays.  The program itself is
# something that takes a while to pack.
$F pack big.7z $F $F $F > said 2>&1 &
p=$!
sleep 1
kill -INT $p
wait $p
is "packing is stopped"		"$(cat said)" "files: stopped"
is "no half of it stays"	"$(ls big* 2>/dev/null)" ""
is  "nothing is left lying"	"$(ls -Ad .files-* /tmp/.files-* 2>/dev/null)" ""

echo "BAD in all: $bad"
cd / && rm -rf $D
exit $bad
