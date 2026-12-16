### Fixes
- On SSP 7.5, `ENABLE` of a communications line no longer stops the machine at the timer transient. The transient now accepts a timer whose interval is given as hours, minutes and seconds, either as a delay or as a time of day; a time that has already passed today runs to the same time tomorrow.
