name=Terminal
icon=f120
exec=rc-service einkterm status >/dev/null 2>&1 || rc-service einkterm restart
client=einkterm
