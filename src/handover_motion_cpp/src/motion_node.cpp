#include <chrono>
#include <memory>
#include <array>
#include "rclcpp/rclcpp.hpp"
#include "handover_motion_cpp/live_planner.hpp"
#include <optional>
#include "tf2_eigen/tf2_eigen.hpp"
#include "tf2/exceptions.h"
//msgs used
#include "sensor_msgs/msg/joint_state.hpp"
#include "handover_interfaces/msg/hand.hpp"
#include "std_srvs/srv/trigger.hpp"
#include "tf2_ros/buffer.hpp"
#include "tf2_ros/transform_listener.hpp"
#include "moveit_msgs/srv/servo_command_type.hpp"
#include "control_msgs/msg/joint_jog.hpp"
#include "geometry_msgs/msg/pose_stamped.hpp"
#include <ruckig/ruckig.hpp>
#include <Eigen/Geometry>

//global variables
// JOG GLOBAL SETTINGS
const double HOME_MAX_VEL = 5;   // rad/s max speed ur5e max speed is 2
const double HOME_DECEL = 2;     // rad/s raise to make decel slope
const double HOME_ERROR = 0.005;   // rad,

// HANDOVER SETTINGS
const double DT = 0.01;            // s, timer period (must match the 20ms timer)
const double MAX_AGE = 0.2;        // s, hand msgs older than this are stale

// Hardcoded Hoem position
const std::array<double, 6> HOME_POSE = {1.5708, -1.95, 1.91, 3.14, -1.55, -3.14};
const std::array<double, 6> OBSERVE_POSE = {1.349, -1.942, 1.5708, 5.020, -1.5708, -3.3573};
// Joint names set by ur5e
const std::array<std::string, 6> JOINT_NAMES = {
  "shoulder_pan_joint", "shoulder_lift_joint", "elbow_joint",
  "wrist_1_joint", "wrist_2_joint", "wrist_3_joint"};



using namespace std::chrono_literals;
using Trigger = std_srvs::srv::Trigger;
using ServoCommandType = moveit_msgs::srv::ServoCommandType;
struct HandInBase {
  Eigen::Vector3d position;
  Eigen::Quaterniond orientation;
  Eigen::Vector3d normal;
};


enum class Mode {IDLE, HOME, HANDOVER, OBSERVE};
class MotionNode : public rclcpp::Node
{
public:
  MotionNode() : Node("motion_node")
  {
    //Servo command type
    servo_cli_ = create_client<ServoCommandType>("/servo_node/switch_command_type");
    //Tf Buffer
    tf_buffer_ = std::make_unique<tf2_ros::Buffer>(get_clock());
    tf_listener_ = std::make_shared<tf2_ros::TransformListener>(*tf_buffer_);
    // initialize home trigger        
    home_srv_ = create_service<Trigger>("go_home",
      [this](Trigger::Request::SharedPtr request, Trigger::Response::SharedPtr response) { goHomeCallback(request, response); });

    // initialize observe position trigger
    observe_srv_ = create_service<Trigger>("go_observe",
      [this](Trigger::Request::SharedPtr request, Trigger::Response::SharedPtr response) { goObserveCallback(request, response); });
    // initialize handover trigger
    handover_srv_ = create_service<Trigger>("start_handover",
      [this](Trigger::Request::SharedPtr request, Trigger::Response::SharedPtr response) { handoverCallback(request, response); });

    //set up Hand msg subscriber
    hand_sub_ = create_subscription<handover_interfaces::msg::Hand>("/hand/right", 10,
      [this](handover_interfaces::msg::Hand::SharedPtr msg) { handMsgCallback(msg); });
    // joint sub
    joint_sub_ = create_subscription<sensor_msgs::msg::JointState>("/joint_states", 10,
      [this](sensor_msgs::msg::JointState::SharedPtr msg) { jointStatesCallback(msg); });

    // Joint publihser
    jog_pub_ = create_publisher<control_msgs::msg::JointJog>("/servo_node/delta_joint_cmds", 10);
    // Pose publisher (handover)
    pose_pub_ = create_publisher<geometry_msgs::msg::PoseStamped>("/servo_node/pose_target_cmds", 10);

    timer_ = create_wall_timer(10ms, [this]() { step(); });
    RCLCPP_INFO(get_logger(), "motion_node started");

  }

private:
  void jointStatesCallback(const sensor_msgs::msg::JointState::SharedPtr msg)
  {
    joint_states_ = msg;
  }
  void handMsgCallback(const handover_interfaces::msg::Hand::SharedPtr msg)
  {
    right_hand_ = msg;
  }
  void goHomeCallback(const std::shared_ptr<std_srvs::srv::Trigger::Request>/*request*/, std::shared_ptr<std_srvs::srv::Trigger::Response> response)
  {
    
    if (mode_ == Mode::HOME) {
      response->success = false;
      response->message = "Already moving to home";
      return;
    }
    if (!joint_states_) {
      response->success = false;
      response->message = "No joint states yet";
      return;
    }
    if (!servo_cli_->service_is_ready()) {
      response->success = false;
      response->message = "Servo not running";
      return;
    }
    mode_ = Mode::IDLE;
    auto servo_req = std::make_shared<ServoCommandType::Request>();
    servo_req->command_type = ServoCommandType::Request::JOINT_JOG;
    servo_cli_->async_send_request(servo_req,
      [this](rclcpp::Client<ServoCommandType>::SharedFuture future) {
        if (future.get()->success) {
          mode_ = Mode::HOME;
          RCLCPP_INFO(get_logger(), "Moving home");
        } else {
          RCLCPP_ERROR(get_logger(), "Servo mode switch failed");
        }
      });
    response->success = true;
    response->message = "Moving Home";
  }
  void goObserveCallback(const std::shared_ptr<std_srvs::srv::Trigger::Request>/*request*/, std::shared_ptr<std_srvs::srv::Trigger::Response> response)
  {
    if (mode_ == Mode::OBSERVE) {
      response->success = false;
      response->message = "Already observing";
      return;
    }
    if (!servo_cli_->service_is_ready()) {
      response->success = false;
      response->message = "Servo not running";
      return;
    }
    mode_ = Mode::OBSERVE;
    auto servo_req = std::make_shared<ServoCommandType::Request>();
    servo_req->command_type = ServoCommandType::Request::JOINT_JOG;
    servo_cli_->async_send_request(servo_req,
      [this](rclcpp::Client<ServoCommandType>::SharedFuture future) {
        if (future.get()->success) {
          RCLCPP_INFO(get_logger(), "Switching to observe");
        } else {
          RCLCPP_ERROR(get_logger(), "Servo mode switch failed");
        }
      });
    response->success = true;
    response->message = "Switching to observe";
  }
  void handoverCallback(const std::shared_ptr<std_srvs::srv::Trigger::Request>/*request*/, std::shared_ptr<std_srvs::srv::Trigger::Response> response)
  {
    if (mode_ == Mode::HANDOVER){
      response->success = false;
      response->message = "Handover already running";
      return;
    }
    if (!servo_cli_->service_is_ready()) {
      response->success = false;
      response->message = "Servo not running";
      return;
    }
    mode_ = Mode::IDLE;
    auto servo_req = std::make_shared<ServoCommandType::Request>();
    servo_req ->command_type = ServoCommandType::Request::POSE;
    servo_cli_->async_send_request(servo_req,
      [this](rclcpp::Client<ServoCommandType>::SharedFuture future) {
        if (future.get()->success) {
          // where the tool is right now = where the planner starts
          auto tool = getToolPose();
          if (!tool) {
            RCLCPP_ERROR(get_logger(), "No held_tool TF, handover not started");
            return;
          }
          planner_ = std::make_unique<LivePlanner>(DT);   // fresh planner every handover
          planner_->start(tool->position, tool->orientation);
          last_pose_ = *tool;                               // hold here until the hand is seen
          mode_ = Mode::HANDOVER;
          RCLCPP_INFO(get_logger(), "Starting Handover");
        } else {
          RCLCPP_ERROR(get_logger(), "Servo mode switch failed");
        }
      });
    
    response->success = true;
    response->message = "Starting Handover";
  }
  void step()
  {
    std::array<double, 6> current;
    std::array<double, 6> error;
    control_msgs::msg::JointJog msg;
    double max_error = 0.0;
    if(mode_ == Mode::HOME){
      if (!joint_states_)return;
      for (size_t i = 0; i < 6; ++i){
        auto iterator = std::find(joint_states_->name.begin(),joint_states_->name.end(), JOINT_NAMES[i]);
        if (iterator == joint_states_->name.end()) {
          RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 1000, "joint %s missing", JOINT_NAMES[i].c_str());
          return;
        }
        size_t idx = iterator - joint_states_->name.begin();
        current[i] = joint_states_->position[idx];
        error[i] = HOME_POSE[i] - current[i];
        max_error = std::max(max_error, std::abs(error[i]));
      }
      
      msg.header.stamp = now();
      msg.joint_names.assign(JOINT_NAMES.begin(), JOINT_NAMES.end());
      if (max_error < HOME_ERROR){
        msg.velocities.assign(6, 0.0);
        jog_pub_->publish(msg);
        mode_ = Mode::IDLE;
        RCLCPP_INFO(get_logger(), "Reached home");
        return;
      }
      double speed = std::min(HOME_MAX_VEL, std::sqrt(2.0 * HOME_DECEL * max_error));
      std::array<double, 6> velocity;
      for (size_t i = 0; i < 6; ++i) {
        velocity[i] = error[i] / max_error * speed;
      }
      msg.velocities.assign(velocity.begin(), velocity.end());


      jog_pub_->publish(msg);
    }
    else if (mode_ == Mode::OBSERVE){
      if (!joint_states_)return;
      for (size_t i = 0; i < 6; ++i){
        auto iterator = std::find(joint_states_->name.begin(),joint_states_->name.end(), JOINT_NAMES[i]);
        if (iterator == joint_states_->name.end()) {
          RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 1000, "joint %s missing", JOINT_NAMES[i].c_str());
          return;
        }
        size_t idx = iterator - joint_states_->name.begin();
        current[i] = joint_states_->position[idx];
        error[i] = OBSERVE_POSE[i] - current[i];
        max_error = std::max(max_error, std::abs(error[i]));
      }
      
      msg.header.stamp = now();
      msg.joint_names.assign(JOINT_NAMES.begin(), JOINT_NAMES.end());
      if (max_error < HOME_ERROR){
        msg.velocities.assign(6, 0.0);
        jog_pub_->publish(msg);
        mode_ = Mode::IDLE;
        RCLCPP_INFO(get_logger(), "Reached observe");
        return;
      }
      double speed = std::min(HOME_MAX_VEL, std::sqrt(2.0 * HOME_DECEL * max_error));
      std::array<double, 6> velocity;
      for (size_t i = 0; i < 6; ++i) {
        velocity[i] = error[i] / max_error * speed;
      }
      msg.velocities.assign(velocity.begin(), velocity.end());
      jog_pub_->publish(msg);
    }
    else if (mode_ == Mode::HANDOVER){
      if (!planner_) return;

      // hand missing or stale -> keep sending the last pose so Servo holds still
      // (sending nothing makes Servo time out and stop, which is the jerk we're fixing)
      bool hand_ok = false;
      if (!right_hand_) {
        RCLCPP_INFO_THROTTLE(get_logger(), *get_clock(), 1000, "No hand detected");
      } else if ((now() - rclcpp::Time(right_hand_->header.stamp)).seconds() > MAX_AGE) {
        RCLCPP_INFO_THROTTLE(get_logger(), *get_clock(), 1000, "Stale hand msg");
      } else {
        hand_ok = true;
      }

      if (hand_ok) {
        auto hand = getHandInBase(*right_hand_);
        if (hand) {
          auto pose = planner_->step(hand->position, hand->orientation, hand->normal);
          if (pose) {
            last_pose_ = *pose;
          } else {
            RCLCPP_ERROR_THROTTLE(get_logger(), *get_clock(), 1000, "Ruckig error, holding last pose");
          }
        }
      }

      geometry_msgs::msg::PoseStamped pose_msg;
      pose_msg.header.stamp = now();
      pose_msg.header.frame_id = "base_link";
      pose_msg.pose.position.x = last_pose_.position.x();
      pose_msg.pose.position.y = last_pose_.position.y();
      pose_msg.pose.position.z = last_pose_.position.z();
      pose_msg.pose.orientation.x = last_pose_.orientation.x();
      pose_msg.pose.orientation.y = last_pose_.orientation.y();
      pose_msg.pose.orientation.z = last_pose_.orientation.z();
      pose_msg.pose.orientation.w = last_pose_.orientation.w();
      pose_pub_->publish(pose_msg);
    }else{
      return;
    }

  }
  // tool pose in base_link, used once when a handover starts
  std::optional<Pose> getToolPose(){
    geometry_msgs::msg::TransformStamped tf;
    try{
      tf = tf_buffer_->lookupTransform("base_link","held_tool", tf2::TimePointZero);
    } catch (const tf2::TransformException & ex) {
      RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 1000, "held_tool TF failed: %s", ex.what());
      return std::nullopt;
    }
    Eigen::Isometry3d T_tool = tf2::transformToEigen(tf);
    return Pose{T_tool.translation(), Eigen::Quaterniond(T_tool.rotation())};
  }

  // hand from leap_link frame into base_link, used every tick
  std::optional<HandInBase> getHandInBase(const handover_interfaces::msg::Hand & hand){
    geometry_msgs::msg::TransformStamped tf;
    try{
      tf = tf_buffer_->lookupTransform("base_link","leap_link", tf2::TimePointZero);
    } catch (const tf2::TransformException & ex) {
      RCLCPP_WARN_THROTTLE(get_logger(), *get_clock(), 1000, "leap_link TF failed: %s", ex.what());
      return std::nullopt;
    }
    Eigen::Isometry3d T_leap = tf2::transformToEigen(tf);

    Eigen::Isometry3d T_palm;
    tf2::fromMsg(hand.palm_pose, T_palm);// palm pose in leap frame
    Eigen::Isometry3d T_palm_base = T_leap * T_palm; // palm pose in base frame

    Eigen::Vector3d n_leap(hand.palm_normal.x, hand.palm_normal.y, hand.palm_normal.z);

    HandInBase out;
    out.position = T_palm_base.translation();
    out.orientation = Eigen::Quaterniond(T_palm_base.rotation());
    out.normal = T_leap.linear() * n_leap;// rotate only, no shift
    return out;
  }
  rclcpp::TimerBase::SharedPtr timer_;
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr home_srv_;
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr observe_srv_;
  rclcpp::Service<std_srvs::srv::Trigger>::SharedPtr handover_srv_;
  rclcpp::Subscription<handover_interfaces::msg::Hand>::SharedPtr hand_sub_;
  handover_interfaces::msg::Hand::SharedPtr right_hand_;
  rclcpp::Subscription<sensor_msgs::msg::JointState>::SharedPtr joint_sub_;
  sensor_msgs::msg::JointState::SharedPtr joint_states_;
  std::unique_ptr<tf2_ros::Buffer> tf_buffer_;
  std::shared_ptr<tf2_ros::TransformListener> tf_listener_;
  rclcpp::Client<ServoCommandType>::SharedPtr servo_cli_;
  rclcpp::Publisher<control_msgs::msg::JointJog>::SharedPtr jog_pub_;
  rclcpp::Publisher<geometry_msgs::msg::PoseStamped>::SharedPtr pose_pub_;
  std::unique_ptr<LivePlanner> planner_;
  Pose last_pose_;
  Mode mode_ = Mode::IDLE;
};

int main(int argc, char ** argv)
{
  rclcpp::init(argc, argv);
  rclcpp::spin(std::make_shared<MotionNode>());
  rclcpp::shutdown();
  return 0;
}