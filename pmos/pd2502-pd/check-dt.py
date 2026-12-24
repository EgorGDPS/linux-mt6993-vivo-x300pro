"""Verify only the offline device tree. No device access."""
from subprocess import check_output

base = "/soc/spmi-arbiter@1c018000/spmi@0/pmic@e"
def prop(node, key, fmt="s"):
    return check_output(["fdtget", "-t", fmt, "test.dtb", base + node, key],
                        text=True).strip()

assert prop("/tcpc", "status") == "okay"
assert prop("/tcpc/connector", "power-role") == "sink"
assert prop("/tcpc/connector", "data-role") == "device"
assert prop("/tcpc/connector", "sink-pdos", "x") == "190c8 2d082"
assert prop("/charger", "input-current-limit-microamp", "u") == "1500000"
assert prop("/charger", "constant-charge-current-max-microamp", "u") == "2000000"
print("DT checks passed")
