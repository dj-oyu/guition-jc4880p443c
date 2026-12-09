"""Use the modern compact SDIO path for plain LAN TCP in phase 55."""


def instrument(host, edit, *, wait_profile):
    path = host / "main/c6_phase.c"
    previous_phase = 54 if wait_profile else 53
    valid_range = f"(phase >= 24 && phase <= {previous_phase})"
    edit(path, valid_range, f"({valid_range} || phase == 55)")
    edit(path, "(phase >= 9 && phase != 13)", "(phase >= 9 && phase != 13 && phase != 55)")
    edit(path, "count = recv(fd, wire.bytes + used, available, 0);",
         "count = recv(fd, payload + used, available, 0);")
