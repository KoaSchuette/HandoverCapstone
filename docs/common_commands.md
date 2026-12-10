# Common commands

Quick reference for the commands used most often. A plain-text copy for copy-pasting is in [common_commands.txt](common_commands.txt); keep both in sync.

Run everything **inside the dev container**, from the repo root, unless it says **host**. Setup is in [setup_linux.md](setup_linux.md).

## Build and source

Build the whole workspace, or one package, then source it in every new terminal:

```bash
cd /workspaces/HandoverCapstone
colcon build                                          # everything
colcon build --packages-select handover_hand_tracking # one package
source install/setup.bash
```

## Make a new package

**Python package with a starter node:**

```bash
cd /workspaces/HandoverCapstone/src
ros2 pkg create handover_voice --build-type ament_python --dependencies rclpy std_msgs --node-name command_listener
#               └ package name                                                          └ node name
```

**Custom messages and services:** add them to the existing `handover_interfaces` package rather than making a new one.

1. Put the file in `src/handover_interfaces/msg/` (e.g. `MyMsg.msg`) or `srv/` (e.g. `MySrv.srv`).
2. Add it to `rosidl_generate_interfaces(...)` in [`src/handover_interfaces/CMakeLists.txt`](../src/handover_interfaces/CMakeLists.txt). Add any new message dependencies to `DEPENDENCIES` there and to `package.xml`.
3. Rebuild and check:

   ```bash
   colcon build --packages-select handover_interfaces
   source install/setup.bash
   ros2 interface show handover_interfaces/msg/MyMsg
   ```

To make a new interfaces package from scratch instead (CMake is required for messages):

```bash
ros2 pkg create my_interfaces --build-type ament_cmake
```

## Ultraleap (hand tracking)

The tracking service runs on the **host**. To check it's seeing your hand, open the control panel on the host:

```bash
ultraleap-hand-tracking-control-panel   # host
```

In the container:

```bash
ros2 run handover_hand_tracking leap_node                    # node only: publishes /hand/right and /hand/left
ros2 launch handover_hand_tracking hand_tracking.launch.py   # node + RViz
```

If `leap_node` fails with `No module named 'leap'`, see [setup_linux.md, step 7](setup_linux.md#if-the-ultraleap-bindings-are-missing).

## RealSense camera

```bash
ros2 launch handover_realsense realsense.launch.py   # camera only: colour + aligned depth, 848x480 at 30 Hz
ros2 run rqt_image_view rqt_image_view               # view /camera/camera/color/image_raw
```

## Skeleton tracking

Run these **from the repo root**: the node loads `models/yolo26n-pose.pt` relative to the current folder. Needs an NVIDIA GPU.

```bash
cd /workspaces/HandoverCapstone
ros2 run handover_skeleton_tracking skeleton_node             # node only (start the RealSense separately)
ros2 launch handover_skeleton_tracking skeleton.launch.py     # RealSense + node + RViz
```

## Bringup: the full handover stack

One launch file starts the UR driver, MoveIt, RViz, the motion planner and the Ultraleap node. Pick a mode:

| Mode | What it does | Command |
|---|---|---|
| `mock` | No robot. The UR driver uses mock hardware, so the arm only moves in RViz. Use it to test planning safely. | `ros2 launch handover_bringup handover.launch.py mode:=mock` |
| `real` | Moves the real UR5e. Needs the robot IP, and the External Control program running on the teach pendant. Keep the e-stop within reach. | `ros2 launch handover_bringup handover.launch.py mode:=real robot_ip:=192.168.1.102` |

Everything above the UR driver behaves the same in both modes.

**Mock:**

```bash
ros2 launch handover_bringup handover.launch.py mode:=mock
```

**Real:**

```bash
ros2 launch handover_bringup handover.launch.py mode:=real robot_ip:=192.168.1.102
```

**URSim (simulated UR5e, no real arm):** URSim runs the real robot's controller software in Docker, so it acts like the real arm, unlike `mock`. Use it to test motion when the arm isn't available.

1. On the **host** (Docker isn't in the container), start URSim:

   ```bash
   source /opt/ros/jazzy/setup.bash                    # host
   ros2 run ur_client_library start_ursim.sh -m ur5e   # host; Ctrl+C stops it
   ```

   If `ur_client_library` isn't found, install it once: `sudo apt install ros-jazzy-ur-client-library`.
2. Open the teach pendant in a browser on the host: <http://192.168.56.101:6080/vnc.html> (or <http://127.0.0.1:6080/vnc.html>), then click **Connect**.
3. Power on: click the red button at the bottom left, **ON**, then **START**, and wait for "Normal". Click **Exit**.
4. First time only: **Program** → **URCaps** → **External Control**, set **Host IP** to `192.168.56.1` (port `50002`), and **Save** the program.
5. In the container, launch with the URSim IP:

   ```bash
   ros2 launch handover_bringup handover.launch.py mode:=real robot_ip:=192.168.56.101
   ```

6. Press **▶ play** on the pendant and wait for `Robot connected to reverse interface` in the launch terminal. Commands work from then on.

Don't jog the arm on the pendant while bringup is running. If you do, restart bringup.

**Template with every argument** (defaults shown; change what you need):

```bash
ros2 launch handover_bringup handover.launch.py mode:=mock robot_ip:= use_rviz:=true use_leap:=true
```

| Argument | Default | Meaning |
|---|---|---|
| `mode` | `mock` | `mock` or `real` |
| `robot_ip` | (empty) | Robot IP; required for `mode:=real` |
| `use_rviz` | `true` | `false` = no RViz |
| `use_leap` | `true` | `false` = no Ultraleap node. Nothing publishes a hand then, so a handover will wait forever. |

**Start a handover** (second terminal, sourced), with your right hand held still over the Ultraleap. Each planner needs its own controller active; see [Switch controllers](#switch-controllers).

```bash
# Bezier (needs scaled_joint_trajectory_controller):
ros2 service call /start_handover std_srvs/srv/Trigger

# live Ruckig (needs forward_position_controller, the default).
# MOCK ONLY, once after every launch: nudge the arm so Servo starts (see below)
ros2 topic pub --once /forward_position_controller/commands std_msgs/msg/Float64MultiArray "{data: [1.5708, -2.05, 2.15, -0.1, 1.55, 0.001]}"
ros2 service call /start_rukig_handover std_srvs/srv/Trigger

# stop the live Ruckig handover:
ros2 service call /stop_handover std_srvs/srv/Trigger
```

The Ruckig service name is spelled `rukig` in `planner_node.py`. If that gets renamed, update this command.

The live Ruckig handover sends poses to MoveIt Servo, which moves the arm. **In mock, nudge the arm once after every launch, before the first live handover.** Servo only starts once it has seen the joints change, and a mock arm standing still never changes. Until then the launch terminal prints `Waiting to receive robot state update.` every second and the arm won't move, even though `/start_rukig_handover` replies `success=True`. Send the nudge command above and wait for those messages to stop. The nudge values are the `home` pose with wrist 3 moved 0.001 rad. The controller jumps straight to whatever it's sent, so only use it while the arm is still at `home` (right after launch). The real arm usually doesn't need it.

If the hand leaves the Ultraleap's view, the handover pauses (the planner logs `stale msg detected`) and carries on when the hand comes back. Use `/stop_handover` to end it.

## Switch controllers

Only one controller drives the arm at a time. Bringup starts `forward_position_controller` by default (set in [`handover.launch.py`](../src/handover_bringup/launch/handover.launch.py)), which the live Ruckig handover streams joint positions to. Bezier handovers and RViz **Plan & Execute** use `scaled_joint_trajectory_controller` instead. Run these in a second terminal while bringup is running:

```bash
ros2 control list_controllers   # shows which controllers are active and which are inactive

# before a Bezier handover or RViz Plan & Execute:
ros2 control switch_controllers --activate scaled_joint_trajectory_controller --deactivate forward_position_controller

# back to the default, before a live Ruckig handover:
ros2 control switch_controllers --activate forward_position_controller --deactivate scaled_joint_trajectory_controller
```

The switch only lasts for the current run. Restarting bringup goes back to the default. With the wrong controller active, Bezier and RViz fail with `Controller is not running`, while Ruckig gives no error and the arm just doesn't move.

## Record a ROS bag

Bags go in `bags/` in the repo root. Run from the repo root, with bringup already running:

```bash
cd /workspaces/HandoverCapstone
ros2 bag record -o bags/gohome_real_1 --start-paused --topics \
  /joint_states \
  /forward_position_controller/commands \
  /servo_node/delta_joint_cmds \
  /servo_node/pose_target_cmds \
  /servo_node/status \
  /hand/right \
  /rosout
```

1. Wait for `All requested topics are subscribed`.
2. Click into the bag terminal and press **SPACE** to start recording. Check it prints `Resuming recording.` (SPACE again pauses.)
3. In another terminal, run the command you want to record, e.g. `ros2 service call /go_home std_srvs/srv/Trigger`.
4. When the motion is done, press **Ctrl+C** in the bag terminal. The bag can't be opened until you do.

Each bag needs a new name: if the folder already exists, recording fails with `Output folder ... already exists`. Use a new name, or delete the old one with `rm -rf bags/<name>`.

Check what was recorded:

```bash
ros2 bag info bags/gohome_real_1
```

## Force sensor: live graph

The UR5e's built-in force sensor is published on `/force_torque_sensor_broadcaster/wrench` whenever bringup is running. Use the **real arm**: mock and URSim don't show real contact forces.

1. Zero the sensor, with the arm still and nothing touching it:

   ```bash
   ros2 service call /io_and_status_controller/zero_ftsensor std_srvs/srv/Trigger
   ```

2. Open the live graph (x, y and z force in newtons). For torque in N·m, change `force` to `torque`:

   ```bash
   ros2 run rqt_plot rqt_plot \
     /force_torque_sensor_broadcaster/wrench/wrench/force/x \
     /force_torque_sensor_broadcaster/wrench/wrench/force/y \
     /force_torque_sensor_broadcaster/wrench/wrench/force/z
   ```

3. Record the test, from the repo root. Use a new name each time, and press **Ctrl+C** when done:

   ```bash
   ros2 bag record -o bags/force_test_1 --topics /force_torque_sensor_broadcaster/wrench /joint_states
   ```

## Handy checks

```bash
ros2 node list
ros2 topic list
ros2 topic hz /camera/camera/color/image_raw
ros2 topic echo /hand/right --once
ros2 topic echo /skeleton/position --once
```
