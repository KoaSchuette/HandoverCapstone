#pragma once

#include <array>
#include <cmath>
#include <optional>
#include <Eigen/Geometry>
#include <ruckig/ruckig.hpp>

const double APPROACH_SPEED = 0.05;

enum class PlannerState { IDLE, APPROACH, INSERT, WAIT_FOR_GRAB };

struct Pose
{
    Eigen::Vector3d position;
    Eigen::Quaterniond orientation;
};


class LivePlanner
{
public:
    LivePlanner(double dt, double approach_distance = 0.1)
    :otg_(dt), approach_distance_(approach_distance)
    {
        // inp_.max_velocity     = {0.25, 0.25, 0.25, 0.5, 0.5, 0.5};
        inp_.max_velocity     = {0.4, 0.4, 0.4, 1.0, 1.0, 1.0};
        inp_.max_acceleration = {1.0, 1.0, 1.0, 2.0, 2.0, 2.0};
        inp_.max_jerk         = {5.0, 5.0, 5.0, 8.0, 8.0, 8.0};

        task_offset_ = Eigen::Quaterniond(Eigen::AngleAxisd(M_PI / 2.0, Eigen::Vector3d::UnitY())); //screw driver flip
    }
    void start(const Eigen::Vector3d & p_0, const Eigen::Quaterniond & q_start,const std::array<double, 6> & v_0 = {}, const std::array<double, 6> & a_0 = {}){
        //p_0 --> tool starting position x y z
        // q_start --> tool orientation a start position
        inp_.current_velocity = v_0;
        inp_.current_acceleration = a_0;

        q_ref_ = q_start.normalized();
        inp_.current_position = {p_0.x(),p_0.y(),p_0.z(),0.0, 0.0, 0.0};
        state_ = PlannerState::APPROACH;
    }
    std::optional<Pose> step(const Eigen::Vector3d & p_palm, const Eigen::Quaterniond & q_palm, const Eigen::Vector3d & n_palm)
    {   
        // p_palm --> Palm position and
        // q_palm --> Rotation of the hand in Quaturion format
        // n_palm --> vector that point out the back of your hand
        // move to the via point first one achieve hit trigger
        Eigen::Quaterniond q_goal = (q_palm*task_offset_);
        Eigen::Vector3d r_target = quatToRotVec(q_goal);
        Eigen::Vector3d d_a  = -n_palm;
        Eigen::Vector3d p_via;
        if (state_ == PlannerState::APPROACH){
            p_via = p_palm - approach_distance_ *d_a;
            inp_.target_position = {p_via.x(),p_via.y(),p_via.z(),r_target.x(),r_target.y(),r_target.z()};
            inp_.target_velocity = {(APPROACH_SPEED*d_a.x()),(APPROACH_SPEED*d_a.y()),(APPROACH_SPEED*d_a.z()),0.0,0.0,0.0};
            inp_.target_acceleration = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
        }else{
            inp_.target_position = {p_palm.x(),p_palm.y(),p_palm.z(),r_target.x(),r_target.y(),r_target.z()};
            inp_.target_velocity = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
            inp_.target_acceleration = {0.0, 0.0, 0.0, 0.0, 0.0, 0.0};
        }

        auto result = otg_.update(inp_,out_);
        if (result < 0) {
            return std::nullopt;   // Ruckig error: don't touch inp_, no new pose
        }
        Eigen::Vector3d tool_pos(out_.new_position[0], out_.new_position[1], out_.new_position[2]);
        
        if (state_ == PlannerState::APPROACH && (tool_pos - p_via).norm() < 0.02) {
            state_ = PlannerState::INSERT;
        } else if (state_ == PlannerState::INSERT && result == ruckig::Result::Finished) {
            state_ = PlannerState::WAIT_FOR_GRAB;
        } else if (state_ == PlannerState::WAIT_FOR_GRAB && (tool_pos - p_palm).norm() > 0.02) {
            state_ = PlannerState::APPROACH;
        }
        out_.pass_to_input(inp_);
        Eigen::Vector3d new_position(out_.new_position[0], out_.new_position[1], out_.new_position[2]);
        Eigen::Quaterniond new_orientation = rotvecToQuat(Eigen::Vector3d(out_.new_position[3], out_.new_position[4], out_.new_position[5]));
        Pose new_pose;
        new_pose.position = new_position;
        new_pose.orientation = new_orientation;
        return new_pose;
    }
    
private:
    Eigen::Vector3d quatToRotVec(const Eigen::Quaterniond & q )const
    {
        Eigen::Quaterniond rel = q_ref_.inverse()* q;
        Eigen::AngleAxisd aa(rel);
        return aa.angle()*aa.axis();
    }
    Eigen::Quaterniond rotvecToQuat(const Eigen::Vector3d & r) const
    {
        double angle = r.norm();
        Eigen::Quaterniond rel = Eigen::Quaterniond::Identity();
        if (angle > 1e-9) {
            rel = Eigen::Quaterniond(Eigen::AngleAxisd(angle, r / angle));
        }
        return q_ref_ * rel;
    }
    ruckig::Ruckig<6> otg_;
    ruckig::InputParameter<6> inp_;
    ruckig::OutputParameter<6> out_;

    PlannerState state_ = PlannerState::IDLE;
    Eigen::Quaterniond q_ref_ = Eigen::Quaterniond::Identity();
    Eigen::Quaterniond task_offset_;
    double approach_distance_;
};
