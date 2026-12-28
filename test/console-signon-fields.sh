# The console's attended IPL SIGN ON panel, read off a transcript rather than
# assumed: where its User ID, Date and Time fields are and what date it
# shows differ between releases (SSP 7.5 and the releases autoinstall builds
# lay the panel out differently).  Sourced by the monitor gates.
#
# console_signon_fields <transcript>
#   The transcript must hold the panel's PUTs and a `show console fields` listing.
#   Sets SIGNON_USER, SIGNON_DATE and SIGNON_TIME to "row col" of the input
#   field on the row of each prompt, and SIGNON_DATE_VALUE to the date the
#   panel shows (empty when it shows none).  Returns 1 when a field is
#   missing.
#
# console_signon_answer
#   Prints the monitor commands that answer the panel: QSECOFR, the date it
#   shows (010196 when it shows none) and the time 990000, which no release
#   accepts: the guest rejects it on its own panel and stays there, so what
#   follows the answer does not depend on the guest clock.
console_signon_fields() {
  _sf_field() {   # _sf_field <prompt> -> "row col" of the field on its row
    _sf_row=$(printf '%s\n' "$1" | sed -n "s/^console: PUT \([0-9]*\),[0-9]* '$2 .*/\1/p" | tail -1)
    [ -n "$_sf_row" ] || return 0
    printf '%s\n' "$1" | grep -v bypass |
      sed -n "s/^console: field *$_sf_row,\([0-9]*\) length .*/$_sf_row \1/p" | head -1
  }
  SIGNON_USER=$(_sf_field "$1" "User ID")
  SIGNON_DATE=$(_sf_field "$1" "Date")
  SIGNON_TIME=$(_sf_field "$1" "Time")
  SIGNON_DATE_VALUE=
  if [ -n "$SIGNON_DATE" ]; then
    SIGNON_DATE_VALUE=$(printf '%s\n' "$1" |
      sed -n "s/^console: PUT ${SIGNON_DATE% *},${SIGNON_DATE#* } '\([0-9]\{6\}\)'.*/\1/p" | tail -1)
  fi
  [ -n "$SIGNON_USER" ] && [ -n "$SIGNON_DATE" ] && [ -n "$SIGNON_TIME" ]
}

console_signon_answer() {
  echo "put console $SIGNON_USER QSECOFR"
  echo "put console $SIGNON_DATE ${SIGNON_DATE_VALUE:-010196}"
  echo "put console $SIGNON_TIME 990000"
  echo "send console Enter"
}
