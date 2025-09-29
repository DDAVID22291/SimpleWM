# xinitrc file for testing our window manager.

# 1. Startup Programs
xload -highlight blue &
sleep 2 && xterm &

# 2. Start Window Manager.
export GLOG_logtostderr=1
exec ./simplewm
