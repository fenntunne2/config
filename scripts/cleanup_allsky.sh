#!/bin/sh
"find -L /config/allsky ! -path "*/timelapse/*" -type f -mmin +2880 -delete"
find -L /config/allsky/timelapse -type f -mmin +1440 -delete
find -L /config/allsky -mindepth 1 -type d -empty -delete
